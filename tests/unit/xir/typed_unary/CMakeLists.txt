xray_c_test(test_xir_typed_unary test_unary.c NAME xir_typed_unary LINK xray_xir_source TIMEOUT 120)

foreach(target test_xir_typed_unary )
    set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
    xray_strict_warnings(${target})
endforeach()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/empty-stdlib")

