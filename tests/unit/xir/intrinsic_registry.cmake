# Physical observer is a distinct consumer; canonical API/native targets keep their ordinary provider.

xray_c_test(test_xir_pointer_owner xir/test_xir_pointer_owner.c NAME xir_pointer_owner LINK xray_xir_scalar
    TIMEOUT 120)
xray_c_test(test_xir_pointer_owner_fault xir/test_xir_pointer_owner.c xir/xir_pointer_owner_probe.c
    NAME xir_pointer_owner_fault LINK xray_xir_scalar DEFINE XR_POINTER_FAULT_CASE=1 TIMEOUT 120)

xray_c_test(test_xir_typed_display_values xir/test_xir_typed_display_values.c NAME xir_typed_display_values
    LINK xray_xir_source TIMEOUT 120)

xray_c_test(test_xir_mem_borrow_source xir/test_xir_mem_borrow_source.c NAME xir_mem_borrow_source
    ARGS ${PROJECT_SOURCE_DIR} LINK xray_xir_source
    DEFINE XR_MEM_COLD_ROOT="${CMAKE_CURRENT_BINARY_DIR}/mem-borrow-cold" TIMEOUT 120)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/mem-borrow-cold")
