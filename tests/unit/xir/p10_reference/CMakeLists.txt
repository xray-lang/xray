# The surfaces that take or refuse types and initializers, and the faults of owned strings.
foreach(surface IN ITEMS type initializer)
    set(target test_xir_p10_${surface}_surface)
    xray_c_test(${target} "${CMAKE_CURRENT_LIST_DIR}/test_${surface}_surface.c"
        LINK xray_xir_source xray_frontend_format TIMEOUT 120)
endforeach()

xray_c_test(test_xir_p10_string_owned_resources "${CMAKE_CURRENT_LIST_DIR}/test_string_owned_resources.c"
    LINK xray_xir_scalar TIMEOUT 120)

xray_stage_windows_asan_runtime("${CMAKE_CURRENT_BINARY_DIR}")
xray_prepend_windows_asan_runtime_to_directory_tests()
