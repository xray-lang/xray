# All format gates consume the unique owned formatter and parser libraries.
file(MAKE_DIRECTORY "${PROJECT_SOURCE_DIR}/build-formatter-owner")
foreach(name test_xfmt_literal test_formatter_strings test_formatter_spelling test_formatter_comments test_fmt_roundtrip)
    xray_c_test(${name} "${CMAKE_CURRENT_LIST_DIR}/${name}.c" LINK xray_ast_signature xray_frontend_format
        PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/build-formatter-owner")
endforeach()
xray_c_test(test_format_owner "${CMAKE_CURRENT_LIST_DIR}/format_owner/test_format_owner.c"
    LINK xray_frontend_format)
