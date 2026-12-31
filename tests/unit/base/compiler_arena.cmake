# The system executable deliberately has no compiler ledger link dependency.
add_library(arena_ledger_production OBJECT "${PROJECT_SOURCE_DIR}/src/base/xcompile_resources.c")

xray_c_test(test_arena_system_link "${CMAKE_CURRENT_LIST_DIR}/test_arena_system_link.c"
    "${PROJECT_SOURCE_DIR}/src/base/xarena.c" "${PROJECT_SOURCE_DIR}/src/base/xarena_backing.c")
foreach(arena_target arena_ledger_production  test_arena_system_link)
    target_include_directories(${arena_target} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_compile_features(${arena_target} PRIVATE c_std_11)
    xray_strict_warnings(${arena_target})
endforeach()

