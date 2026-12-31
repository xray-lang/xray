xray_c_test(test_xir_typed_body test_body.c NAME xir_typed_body LINK xray_xir_source
    DEFINE XR_MAP_LIBRARY_ROOT="${CMAKE_CURRENT_BINARY_DIR}" TIMEOUT 600
    PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

xray_c_test(test_xir_typed_tuple_control test_tuple_source_control.c NAME xir_typed_tuple_source_control
    ARGS "${CMAKE_CURRENT_SOURCE_DIR}/tuple_contracts.xr" LINK xray_xir_source TIMEOUT 120)
xray_c_test(test_xir_typed_nominal_control test_nominal_source_control.c
    NAME xir_typed_nominal_source_control ARGS "${CMAKE_CURRENT_SOURCE_DIR}/nominal_contracts.xr"
    LINK xray_xir_source TIMEOUT 120)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/empty-stdlib")

xray_stage_windows_asan_runtime("${CMAKE_CURRENT_BINARY_DIR}")
xray_prepend_windows_asan_runtime_to_directory_tests()
