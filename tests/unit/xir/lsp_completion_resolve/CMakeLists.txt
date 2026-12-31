set(resolve_generated "${CMAKE_CURRENT_BINARY_DIR}/lsp-completion-resolve")
set(resolve_fixture "${CMAKE_CURRENT_LIST_DIR}")
foreach(kind current producer)
    if(kind STREQUAL "current")
        set(resolve_input "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_handlers_textdoc.c")
        set(resolve_function xlsp_handle_td_completion_resolve)
    else()
        set(resolve_input "${PROJECT_SOURCE_DIR}/src/app/lsp/xlsp_completion.c")
        set(resolve_function make_completion_item)
    endif()
    add_custom_command(OUTPUT "${resolve_generated}/${kind}.inc.c"
        COMMAND ${XRAY_PYTHON} -X utf8 "${resolve_fixture}/extract.py"
            "${resolve_input}" "${resolve_generated}/${kind}.inc.c" "${resolve_function}"
        DEPENDS "${resolve_input}" "${resolve_fixture}/extract.py" VERBATIM)
endforeach()
set_source_files_properties("${resolve_generated}/current.inc.c" "${resolve_generated}/producer.inc.c"
    PROPERTIES HEADER_FILE_ONLY TRUE)
foreach(target IN ITEMS test_lsp_completion_resolve)
    add_executable(${target} "${resolve_fixture}/test_resolve.c"
        "${resolve_generated}/current.inc.c" "${resolve_generated}/producer.inc.c"
        "${PROJECT_SOURCE_DIR}/tests/unit/xir/lsp_json_clone/test_allocator.c"
        "${PROJECT_SOURCE_DIR}/tests/unit/xir/lsp_json_clone/json_owner.c"
        "${PROJECT_SOURCE_DIR}/src/base/xutf8.c")
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/src/base"
        "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/tests/unit/xir/lsp_json_clone" "${resolve_generated}")
    target_compile_features(${target} PRIVATE c_std_11)
    xray_strict_warnings(${target})
endforeach()

add_test(NAME test_lsp_completion_resolve COMMAND test_lsp_completion_resolve)
set_tests_properties(test_lsp_completion_resolve PROPERTIES TIMEOUT 120 LABELS "lsp")
