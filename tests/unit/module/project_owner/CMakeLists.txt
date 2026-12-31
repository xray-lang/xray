add_executable(test_project_owner test_project_owner.c)
target_link_libraries(test_project_owner PRIVATE xray_source_compile bcrypt)
set_target_properties(test_project_owner PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
target_include_directories(test_project_owner PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
xray_strict_warnings(test_project_owner)
add_test(NAME test_project_owner COMMAND ${XRAY_PYTHON} -X utf8
 "${CMAKE_CURRENT_LIST_DIR}/test_project_owner.py" $<TARGET_FILE:test_project_owner>)
set_tests_properties(test_project_owner PROPERTIES TIMEOUT 900 COST 180)
