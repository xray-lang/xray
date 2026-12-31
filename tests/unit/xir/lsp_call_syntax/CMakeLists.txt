foreach(part call argument)
    xray_c_test(test_lsp_${part}_syntax "${CMAKE_CURRENT_LIST_DIR}/test_${part}_syntax.c"
        INCLUDE "${PROJECT_SOURCE_DIR}/tests/unit/xir" LINK xray_lsp_source_syntax
        LABELS "lsp;metadata" TIMEOUT 300)
    if(WIN32)
        target_link_libraries(test_lsp_${part}_syntax PRIVATE bcrypt)
    endif()
endforeach()
