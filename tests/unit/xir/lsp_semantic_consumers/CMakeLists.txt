xray_c_test(test_lsp_semantic_provider "${CMAKE_CURRENT_LIST_DIR}/test_provider.c"
    "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_semantic_tokens.c" "${PROJECT_SOURCE_DIR}/src/base/xutf8.c"
    LABELS "lsp" TIMEOUT 120)
add_executable(test_lsp_semantic_source "${CMAKE_CURRENT_LIST_DIR}/test_source_semantic.c")
target_link_libraries(test_lsp_semantic_source PRIVATE xray_lsp_source_workspace)
if(WIN32)
    target_link_libraries(test_lsp_semantic_source PRIVATE bcrypt)
endif()
foreach(target test_lsp_semantic_provider test_lsp_semantic_source)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/src/base" "${PROJECT_SOURCE_DIR}/tests/unit/xir")
    target_compile_features(${target} PRIVATE c_std_11)
    xray_strict_warnings(${target})
endforeach()
add_test(NAME test_lsp_semantic_source COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_LIST_DIR}/test_source_semantic.py" "$<TARGET_FILE:test_lsp_semantic_source>" "${PROJECT_SOURCE_DIR}/stdlib")
set_tests_properties(test_lsp_semantic_source PROPERTIES TIMEOUT 120 LABELS "lsp;metadata")
