xray_c_test(test_parser_resources "${CMAKE_CURRENT_LIST_DIR}/test_parser_resources.c"
    LINK xray_compiler_parser)


xray_c_test(test_parser_arrow_syntax "${CMAKE_CURRENT_LIST_DIR}/test_parser_arrow_syntax.c"
    LINK xray_compiler_parser TIMEOUT 120)

xray_c_test(test_parser_request "${CMAKE_CURRENT_LIST_DIR}/test_parser_request.c" LINK xray_compiler_parser
    TIMEOUT 120)
if(WIN32)
    target_sources(test_parser_request PRIVATE "${PROJECT_SOURCE_DIR}/src/os/win/time_win.c")
else()
    target_sources(test_parser_request PRIVATE "${PROJECT_SOURCE_DIR}/src/os/unix/time_unix.c")
endif()
