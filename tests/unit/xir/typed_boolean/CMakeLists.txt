xray_c_test(test_xir_typed_boolean test_boolean.c NAME xir_typed_boolean LINK xray_xir_source TIMEOUT 120)

foreach(target test_xir_typed_boolean )
    set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
    xray_strict_warnings(${target})
endforeach()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/empty-stdlib")

