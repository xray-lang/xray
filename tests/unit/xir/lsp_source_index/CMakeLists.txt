xray_c_test(test_lsp_source_index "${CMAKE_CURRENT_LIST_DIR}/test_source_index.c"
    "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_source_index.c" LINK xray_lsp_source_syntax
    LABELS "lsp;metadata" TIMEOUT 300)
