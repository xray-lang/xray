xray_c_test(test_xir_typed_display_values xir/test_xir_typed_display_values.c NAME xir_typed_display_values
    LINK xray_xir_source TIMEOUT 120)

xray_c_test(test_xir_mem_borrow_source xir/test_xir_mem_borrow_source.c NAME xir_mem_borrow_source
    ARGS ${PROJECT_SOURCE_DIR} LINK xray_xir_source
    DEFINE XR_MEM_COLD_ROOT="${CMAKE_CURRENT_BINARY_DIR}/mem-borrow-cold" TIMEOUT 120)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/mem-borrow-cold")
