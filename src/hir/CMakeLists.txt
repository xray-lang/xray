# The program tree reads parsed syntax and the shared type pool. It links no
# part of XIR, so the compiler can later take the tree as its input without a
# dependency cycle.
add_library(xray_hir_tree STATIC xhir_tree.c xhir_tree_build.c xhir_tree_pool.c xhir_captures.c xhir_threads.c
    xhir_tree_infer.c xhir_tree_withdraw.c xhir_tree_lent.c ../shared/xr_core_intrinsic_registry.c)
target_link_libraries(xray_hir_tree PUBLIC xray_compiler_parser xray_types)
target_compile_features(xray_hir_tree PUBLIC c_std_11)
set_target_properties(xray_hir_tree PROPERTIES C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(xray_hir_tree PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(xray_hir_tree PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
