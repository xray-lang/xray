# Knowledge lookup has no Source, analyzer or execution dependency.
xray_c_test(test_mcp_knowledge ${CMAKE_CURRENT_LIST_DIR}/test_mcp_knowledge.c
    ${PROJECT_SOURCE_DIR}/src/app/mcp/xmcp_knowledge.c
    ${PROJECT_SOURCE_DIR}/src/app/mcp/xmcp_knowledge_generated.c INCLUDE ${PROJECT_SOURCE_DIR}/src/app/mcp
    LABELS "mcp")
