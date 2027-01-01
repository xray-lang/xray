# The language server. What a client sees is checked by tests/cli/run_language_server.py
# against the real process. Here are the parts that no session can show: refused
# allocations, released memory, the order of threads and structures of the protocol.
set(lsp_dir "${CMAKE_CURRENT_LIST_DIR}")
set(lsp_xir "${PROJECT_SOURCE_DIR}/tests/unit/xir")
set(lsp_sources "${PROJECT_SOURCE_DIR}/src/app/lsp")

# A test of the parts of the server.
#   lsp_test(NAME SOURCE ... [SCRIPT] [TIMEOUT s])
# SCRIPT: <source>.py beside the C source starts the program with a folder of its own.
function(lsp_test name source)
    cmake_parse_arguments(PARSE_ARGV 2 T "SCRIPT" "TIMEOUT" "")
    if(NOT T_TIMEOUT)
        set(T_TIMEOUT 120)
    endif()
    if(T_SCRIPT)
        add_executable(${name} "${lsp_dir}/${source}.c" ${T_UNPARSED_ARGUMENTS})
        target_include_directories(${name} PRIVATE "${lsp_dir}" "${lsp_xir}" ${XRAY_COMMON_INCLUDES})
        target_link_libraries(${name} PRIVATE xray_lsp)
        xray_strict_warnings(${name})
        add_test(NAME ${name} COMMAND ${XRAY_PYTHON} -B -X utf8 "${lsp_dir}/${source}.py"
            $<TARGET_FILE:${name}> "${PROJECT_SOURCE_DIR}/stdlib")
        set_tests_properties(${name} PROPERTIES TIMEOUT ${T_TIMEOUT} LABELS "lsp")
    else()
        xray_c_test(${name} "${lsp_dir}/${source}.c" ${T_UNPARSED_ARGUMENTS}
            INCLUDE "${lsp_dir}" "${lsp_xir}" LINK xray_lsp LABELS "lsp" TIMEOUT ${T_TIMEOUT})
    endif()
    if(WIN32)
        target_link_libraries(${name} PRIVATE bcrypt)
    endif()
endfunction()

lsp_test(test_lsp_alias_spans test_alias_spans)
lsp_test(test_lsp_argument_syntax test_argument_syntax TIMEOUT 300)
lsp_test(test_lsp_call_syntax test_call_syntax TIMEOUT 300)
lsp_test(test_lsp_check test_check SCRIPT TIMEOUT 600)
lsp_test(test_lsp_document_store test_document_store)
lsp_test(test_lsp_format test_format)
lsp_test(test_lsp_imports test_imports)
lsp_test(test_lsp_index_pool test_index_pool SCRIPT TIMEOUT 300)
lsp_test(test_lsp_index_store test_index_store)
lsp_test(test_lsp_lines test_lines)
lsp_test(test_lsp_named_arguments named_arguments/test_named_arguments SCRIPT)
lsp_test(test_lsp_on_type test_on_type)
lsp_test(test_lsp_params test_params)
lsp_test(test_lsp_query test_query SCRIPT TIMEOUT 600)
lsp_test(test_lsp_reader test_reader)
lsp_test(test_lsp_scope test_scope SCRIPT)
lsp_test(test_lsp_selection test_selection)
lsp_test(test_lsp_semantic_source test_semantic_source SCRIPT)
lsp_test(test_lsp_source_index test_source_index TIMEOUT 300)
lsp_test(test_lsp_workspace test_workspace SCRIPT TIMEOUT 600)
set_tests_properties(test_lsp_check test_lsp_query test_lsp_workspace PROPERTIES COST 40)

# These compile a source of the server themselves, with an allocator that counts
# and refuses, and take only what that source needs.
find_package(Threads REQUIRED)
if(WIN32)
    set(lsp_clock "${PROJECT_SOURCE_DIR}/src/os/win/time_win.c")
else()
    set(lsp_clock "${PROJECT_SOURCE_DIR}/src/os/unix/time_unix.c")
endif()
xray_c_test(test_lsp_async "${lsp_dir}/test_async.c" "${lsp_clock}" LINK Threads::Threads LABELS "lsp")
xray_c_test(test_lsp_envelope "${lsp_dir}/test_envelope.c" "${PROJECT_SOURCE_DIR}/src/base/xutf8.c"
    INCLUDE "${lsp_dir}" "${lsp_sources}" LABELS "lsp")
xray_c_test(test_lsp_protocol_message "${lsp_dir}/test_protocol_message.c" "${PROJECT_SOURCE_DIR}/src/base/xutf8.c"
    INCLUDE "${lsp_dir}" LABELS "lsp")
xray_c_test(test_lsp_semantic_provider "${lsp_dir}/test_semantic_provider.c"
    "${lsp_sources}/xlsp_semantic_tokens.c" "${PROJECT_SOURCE_DIR}/src/base/xutf8.c" LABELS "lsp")

foreach(part clone decode)
    xray_c_test(test_lsp_json_${part} "${lsp_dir}/json_clone/test_${part}.c" "${lsp_dir}/json_clone/test_allocator.c"
        "${lsp_dir}/json_clone/json_owner.c" "${PROJECT_SOURCE_DIR}/src/base/xutf8.c" LABELS "lsp")
endforeach()
xray_c_test(test_lsp_json "${lsp_dir}/test_lsp_json.c" "${PROJECT_SOURCE_DIR}/src/base/xjson.c"
    "${PROJECT_SOURCE_DIR}/src/base/xutf8.c" LABELS "lsp")
xray_c_test(test_lsp_stdlib "${lsp_dir}/test_lsp_stdlib.c" "${lsp_sources}/xlsp_stdlib.c"
    INCLUDE "${lsp_sources}" LABELS "lsp")
add_test(NAME test_lsp_stdlib_generator COMMAND ${XRAY_PYTHON} -B -X utf8 "${lsp_dir}/test_gen_stdlib_types.py")
set_tests_properties(test_lsp_stdlib_generator PROPERTIES LABELS "lsp;metadata" TIMEOUT 120)
