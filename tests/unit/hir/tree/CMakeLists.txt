foreach(_hir_tree_test tree types withdraw captures)
    add_executable(test_hir_${_hir_tree_test} test_${_hir_tree_test}.c)
    target_link_libraries(test_hir_${_hir_tree_test} PRIVATE xray_hir_tree)
    target_include_directories(test_hir_${_hir_tree_test} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    set_target_properties(test_hir_${_hir_tree_test} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
    if(MSVC)
        target_compile_options(test_hir_${_hir_tree_test} PRIVATE /W4 /WX /utf-8)
    else()
        target_compile_options(test_hir_${_hir_tree_test} PRIVATE -Wall -Wextra -Werror -pedantic)
    endif()
endforeach()
add_test(NAME hir_tree COMMAND test_hir_tree)
add_test(NAME hir_tree_types COMMAND test_hir_types)
add_test(NAME hir_tree_withdraw COMMAND test_hir_withdraw)
add_test(NAME hir_tree_captures COMMAND test_hir_captures)
set_tests_properties(hir_tree hir_tree_types hir_tree_withdraw hir_tree_captures PROPERTIES
    TIMEOUT 120 LABELS "unit;hir;frontend;ownership;resources")
# Comparing names runs the whole compiler on every program. Its other tests
# already do that under a sanitizer, and the names do not depend on one.
set(_hir_tree_names --names)
if(ENABLE_SANITIZERS OR ENABLE_ASAN OR ENABLE_UBSAN OR ENABLE_TSAN OR ENABLE_MSAN)
    set(_hir_tree_names)
endif()
add_test(NAME hir_tree_corpus COMMAND ${XRAY_PYTHON} -B -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/run_corpus.py" "$<TARGET_FILE:xray_hirdump>" "${PROJECT_SOURCE_DIR}" ${_hir_tree_names})
set_tests_properties(hir_tree_corpus PROPERTIES TIMEOUT 600 PROCESSORS 4 LABELS "unit;hir;frontend;source")
add_test(NAME compare_checked_code COMMAND ${XRAY_PYTHON} -B -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/test_compare_checked_code.py" "$<TARGET_FILE:xray_hirdump>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(compare_checked_code PROPERTIES TIMEOUT 120 LABELS "unit;hir;frontend;source")
add_test(NAME constructed_code_check COMMAND ${XRAY_PYTHON} -B -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/run_constructed_check.py" "$<TARGET_FILE:xray_hirdump>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(constructed_code_check PROPERTIES TIMEOUT 600 PROCESSORS 4 LABELS "unit;xir;frontend;source")
