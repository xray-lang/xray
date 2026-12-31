xray_c_test(test_xir_root_effects ${CMAKE_CURRENT_LIST_DIR}/test_xir_root_effects.c LINK xray_xir_source
    DEFINE XR_ROOT_EFFECT_FIXTURES="${PROJECT_SOURCE_DIR}/tests/fixtures/xir_root_effects"
    XR_ROOT_EFFECT_STDLIB="${PROJECT_SOURCE_DIR}/stdlib" LABELS "metadata" TIMEOUT 600)

set(nosuspend_cold_root "${CMAKE_CURRENT_BINARY_DIR}/nosuspend_cold")
file(MAKE_DIRECTORY "${nosuspend_cold_root}/time")
xray_c_test(test_xir_nosuspend_cold ${CMAKE_CURRENT_LIST_DIR}/test_xir_nosuspend_cold.c
    ARGS "${nosuspend_cold_root}" LINK xray_xir_source
    DEFINE XR_NOSUSPEND_COLD_STDLIB="${PROJECT_SOURCE_DIR}/stdlib" TIMEOUT 120)
