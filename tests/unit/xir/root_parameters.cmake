xray_c_test(test_xir_root_parameter_source ${CMAKE_CURRENT_LIST_DIR}/test_xir_root_parameter_source.c
    LINK xray_xir_source
    DEFINE XR_ROOT_PARAMETER_SOURCE_FIXTURES="${CMAKE_CURRENT_BINARY_DIR}/root_parameter_source" TIMEOUT 600)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/root_parameter_source")
