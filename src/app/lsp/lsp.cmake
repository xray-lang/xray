# The language server: one library that `xray lsp` and the tests link.
include_guard(GLOBAL)
add_library(xray_lsp STATIC
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_async.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_config.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_diagnostics.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_document_notification.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_document_owner.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_document_store.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_framing.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_handlers_lifecycle.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_handlers_textdoc.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_handlers_workspace.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_ignore.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_index_pool.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_index_scan.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_initialize_result.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_log.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_open_texts.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_pending_requests.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_protocol_message.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_protocol_output.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_query.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_query_params.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_reader.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_requests.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_semantic_tokens.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_server.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_bindings.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_buffer.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_call_hierarchy.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_check.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_completion.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_config.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_file.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_file_uri.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_folders.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_format.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_imports.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_index.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_index_store.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_initialize.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_lenses.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_lines.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_links.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_names.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_navigation.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_on_type.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_parameter_json.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_params.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_query.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_references.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_rename.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_rename_check.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_scope.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_selection.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_settings.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_signature.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_syntax.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_type_hierarchy.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_type_json.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_watch.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_source_workspace.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_token_update.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_transport.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_watcher_registration.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_workspace.c
    ${CMAKE_CURRENT_LIST_DIR}/xlsp_workspace_symbols.c
    ${CMAKE_SOURCE_DIR}/src/base/xjson.c
)
target_link_libraries(xray_lsp PUBLIC xray_source_compile xray_frontend_format)
target_include_directories(xray_lsp PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_compile_features(xray_lsp PUBLIC c_std_11)
if(WIN32)
    target_sources(xray_lsp PRIVATE ${CMAKE_SOURCE_DIR}/src/os/win/thread_win.c)
else()
    target_sources(xray_lsp PRIVATE ${CMAKE_SOURCE_DIR}/src/os/unix/thread_unix.c)
endif()
if(MSVC)
    target_compile_options(xray_lsp PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(xray_lsp PRIVATE -Wall -Wextra -Werror)
endif()
