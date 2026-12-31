# Included by the real repository build; no legacy core dependency.
xray_c_test(test_fmt_comment_guard "${CMAKE_CURRENT_LIST_DIR}/test_fmt_comment_guard.c"
    "${PROJECT_SOURCE_DIR}/src/app/cli/xcli_spec.c" "${PROJECT_SOURCE_DIR}/src/app/cli/xcli_parser.c"
    "${PROJECT_SOURCE_DIR}/src/app/cli/xcli_diag.c" "${PROJECT_SOURCE_DIR}/src/app/cli/xcli_output.c"
    "${PROJECT_SOURCE_DIR}/src/app/cli/xcli_help.c"
    LINK xray_frontend_format xray_source_compile xray_xir_publication)
if(WIN32)
    target_sources(test_fmt_comment_guard PRIVATE "${PROJECT_SOURCE_DIR}/src/os/win/fd_win.c"
        "${PROJECT_SOURCE_DIR}/src/os/win/time_win.c")
else()
    target_sources(test_fmt_comment_guard PRIVATE "${PROJECT_SOURCE_DIR}/src/os/unix/fd_unix.c"
        "${PROJECT_SOURCE_DIR}/src/os/unix/time_unix.c")
endif()

if(NOT WIN32)
    return()
endif()
set(fmt_cli_sources "${PROJECT_SOURCE_DIR}/src/app/cli/xcmd_fmt.c"
    "${PROJECT_SOURCE_DIR}/src/app/cli/xcli_spec.c" "${PROJECT_SOURCE_DIR}/src/app/cli/xcli_parser.c"
    "${PROJECT_SOURCE_DIR}/src/app/cli/xcli_diag.c" "${PROJECT_SOURCE_DIR}/src/app/cli/xcli_output.c"
    "${PROJECT_SOURCE_DIR}/src/app/cli/xcli_help.c" "${PROJECT_SOURCE_DIR}/src/os/win/fd_win.c"
    "${PROJECT_SOURCE_DIR}/src/os/win/time_win.c")
add_executable(fmt_owner_driver "${CMAKE_CURRENT_LIST_DIR}/fmt_owner_driver.c" ${fmt_cli_sources})
target_link_libraries(fmt_owner_driver PRIVATE xray_frontend_format xray_source_compile xray_xir_publication)
target_include_directories(fmt_owner_driver PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include" "${CMAKE_BINARY_DIR}/generated")
xray_strict_warnings(fmt_owner_driver)
add_library(format_protocol_compile_probe OBJECT EXCLUDE_FROM_ALL
    "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_format.c" "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_handlers_textdoc.c"
    "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_server.c" "${PROJECT_SOURCE_DIR}/src/app/mcp/xmcp_tools_lang.c")
target_link_libraries(format_protocol_compile_probe PRIVATE xray_frontend_format)
target_include_directories(format_protocol_compile_probe PRIVATE ${XRAY_COMMON_INCLUDES})
xray_strict_warnings(format_protocol_compile_probe)

add_test(NAME fmt_owner_cases COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_LIST_DIR}/fmt_owner_cases.py"
    --driver "$<TARGET_FILE:fmt_owner_driver>" --output "${CMAKE_CURRENT_BINARY_DIR}/fmt-owner-cases")
set_tests_properties(fmt_owner_cases PROPERTIES TIMEOUT 120)

set(protocol_selection "${CMAKE_CURRENT_BINARY_DIR}/protocol-selected.inc")
add_custom_command(OUTPUT "${protocol_selection}"
    COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_LIST_DIR}/extract_protocol.py" --root "${PROJECT_SOURCE_DIR}" --output "${protocol_selection}"
    DEPENDS "${CMAKE_CURRENT_LIST_DIR}/extract_protocol.py"
      "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_server.c" "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_handlers_textdoc.c"
      "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_transport.c" "${PROJECT_SOURCE_DIR}/src/app/mcp/xmcp_tools_lang.c"
      "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_document_owner.c"
      "${PROJECT_SOURCE_DIR}/src/app/mcp/xmcp_source.c"
      "${PROJECT_SOURCE_DIR}/src/app/mcp/xmcp_result.c" VERBATIM)

set(fmt_fault_sources ${fmt_cli_sources})
list(REMOVE_ITEM fmt_fault_sources "${PROJECT_SOURCE_DIR}/src/app/cli/xcmd_fmt.c")
add_executable(fmt_owner_faults "${CMAKE_CURRENT_LIST_DIR}/fmt_owner_driver.c" "${CMAKE_CURRENT_LIST_DIR}/test_fmt_dir_io.c" "${CMAKE_CURRENT_LIST_DIR}/test_fmt_command_io.c" ${fmt_fault_sources})
target_compile_definitions(fmt_owner_faults PRIVATE FMT_INJECTED=1)
xray_strict_warnings(fmt_owner_faults)
target_include_directories(fmt_owner_faults PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include" "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(fmt_owner_faults PRIVATE xray_frontend_format xray_source_compile xray_xir_publication)

add_test(NAME fmt_owner_faults COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_LIST_DIR}/fmt_owner_faults.py"
    --driver "$<TARGET_FILE:fmt_owner_faults>" --output "${CMAKE_CURRENT_BINARY_DIR}/fmt-owner-faults")
set_tests_properties(fmt_owner_faults PROPERTIES TIMEOUT 180 COST 20)
