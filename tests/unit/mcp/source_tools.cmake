xray_c_test(test_mcp_source_tools ${CMAKE_CURRENT_LIST_DIR}/test_mcp_source_tools.c LINK xray_mcp
    LABELS "mcp" TIMEOUT 120)

get_target_property(_mcp_fault_sources xray_mcp SOURCES)
get_target_property(_mcp_fault_links xray_mcp LINK_LIBRARIES)
add_library(xray_mcp_faults STATIC ${_mcp_fault_sources})
target_link_libraries(xray_mcp_faults PUBLIC ${_mcp_fault_links})
target_include_directories(xray_mcp_faults PUBLIC ${PROJECT_SOURCE_DIR}/src)
if(MSVC)
    target_compile_options(xray_mcp_faults PRIVATE /W4 /WX /utf-8
        /FI${CMAKE_CURRENT_LIST_DIR}/mcp_json_allocations.h)
else()
    target_compile_options(xray_mcp_faults PRIVATE -Wall -Wextra -Werror
        -include ${CMAKE_CURRENT_LIST_DIR}/mcp_json_allocations.h)
endif()
xray_c_test(test_mcp_json_faults ${CMAKE_CURRENT_LIST_DIR}/test_mcp_json_faults.c LINK xray_mcp_faults
    LABELS "mcp" TIMEOUT 120 PROPERTIES COST 10)

set_tests_properties(test_mcp_json_faults PROPERTIES ENVIRONMENT "XRAY_STDLIB_PATH=${PROJECT_SOURCE_DIR}/stdlib")

xray_c_test(test_mcp_publication_faults ${CMAKE_CURRENT_LIST_DIR}/test_mcp_publication_faults.c
    LINK xray_mcp_faults LABELS "mcp" TIMEOUT 120 PROPERTIES COST 1)

xray_c_test(test_mcp_knowledge_faults ${CMAKE_CURRENT_LIST_DIR}/test_mcp_json_faults.c LINK xray_mcp_faults
    DEFINE MCP_KNOWLEDGE_FAULTS=1 LABELS "mcp" TIMEOUT 120 PROPERTIES COST 2)
