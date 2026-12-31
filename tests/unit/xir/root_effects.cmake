xray_c_test(test_xir_root_effects ${CMAKE_CURRENT_LIST_DIR}/test_xir_root_effects.c LINK xray_xir_source
    DEFINE XR_ROOT_EFFECT_FIXTURES="${PROJECT_SOURCE_DIR}/tests/fixtures/xir_root_effects"
    XR_ROOT_EFFECT_STDLIB="${PROJECT_SOURCE_DIR}/stdlib" LABELS "metadata" TIMEOUT 600)

set(strict_suspend_cold_root "${CMAKE_CURRENT_BINARY_DIR}/strict_suspend_cold")
file(MAKE_DIRECTORY "${strict_suspend_cold_root}/time")
xray_c_test(test_xir_strict_suspend_cold ${CMAKE_CURRENT_LIST_DIR}/test_xir_strict_suspend_cold.c
    ARGS "${strict_suspend_cold_root}" LINK xray_xir_source
    DEFINE XR_STRICT_SUSPEND_COLD_STDLIB="${PROJECT_SOURCE_DIR}/stdlib" TIMEOUT 120)
