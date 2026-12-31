set(generated "${CMAKE_CURRENT_BINARY_DIR}/generated/stdlib_embedded_sources.inc")
add_custom_command(OUTPUT "${generated}"
    COMMAND ${XRAY_PYTHON} -X utf8 "${PROJECT_SOURCE_DIR}/scripts/generate_stdlib_embedded.py"
        --submodule-source "${PROJECT_SOURCE_DIR}/stdlib/path/_lexical.xr"
        --root "${PROJECT_SOURCE_DIR}" --source-output "${generated}" "${PROJECT_SOURCE_DIR}/stdlib/io/io.xr" "${PROJECT_SOURCE_DIR}/stdlib/path/path.xr"
    DEPENDS "${PROJECT_SOURCE_DIR}/scripts/generate_stdlib_embedded.py"
        "${PROJECT_SOURCE_DIR}/stdlib/path/_lexical.xr" "${PROJECT_SOURCE_DIR}/stdlib/io/io.xr" "${PROJECT_SOURCE_DIR}/stdlib/path/path.xr" VERBATIM)
add_executable(test_module_owner test_module_owner.c "${generated}"
    "${PROJECT_SOURCE_DIR}/src/module/xmodule_graph.c" "${PROJECT_SOURCE_DIR}/src/module/xmodule_resolver.c"
    "${PROJECT_SOURCE_DIR}/src/module/xmodule_overlay.c" "${PROJECT_SOURCE_DIR}/src/module/xmodule_position.c"
    "${PROJECT_SOURCE_DIR}/src/module/xmodule_identity.c" "${PROJECT_SOURCE_DIR}/src/module/xmodule_identity_view.c"
    "${PROJECT_SOURCE_DIR}/src/module/xmodule_fingerprint.c" "${PROJECT_SOURCE_DIR}/src/module/stdlib_embedded.c"
    "${PROJECT_SOURCE_DIR}/src/module/xlockfile.c" "${PROJECT_SOURCE_DIR}/src/module/xsemver.c"
    "${PROJECT_SOURCE_DIR}/src/xir/xxir_library_catalog.c" "${PROJECT_SOURCE_DIR}/src/base/xhashmap.c"
    "${PROJECT_SOURCE_DIR}/src/base/xio_policy.c" "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c" "${PROJECT_SOURCE_DIR}/src/base/xfileio.c"
    "${PROJECT_SOURCE_DIR}/src/os/win/fs_win.c" "${PROJECT_SOURCE_DIR}/src/os/win/dir_win.c"
    "${PROJECT_SOURCE_DIR}/src/os/win/file_read_win.c" "${PROJECT_SOURCE_DIR}/src/os/win/proc_self_win.c")
target_link_libraries(test_module_owner PRIVATE xray_compiler_parser xray_xir bcrypt userenv)
target_include_directories(test_module_owner PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}/generated")
set_target_properties(test_module_owner PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
xray_strict_warnings(test_module_owner)
add_test(NAME test_module_owner COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_LIST_DIR}/test_module_owner.py" $<TARGET_FILE:test_module_owner>)
set_tests_properties(test_module_owner PROPERTIES TIMEOUT 240)
add_test(NAME test_module_owner_census COMMAND ${XRAY_PYTHON} -X utf8
    "${CMAKE_CURRENT_LIST_DIR}/test_module_owner.py" $<TARGET_FILE:test_module_owner> --l3-census)
set_tests_properties(test_module_owner_census PROPERTIES TIMEOUT 240)

if(COMMAND xray_prepend_windows_asan_runtime_to_directory_tests)
    xray_prepend_windows_asan_runtime_to_directory_tests()
endif()
