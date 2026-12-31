if(NOT WIN32)
    return()
endif()
foreach(mode injected production)
    add_executable(test_windows_path_${mode}
        "${CMAKE_CURRENT_LIST_DIR}/windows_path_owner/test_windows_path.c"
        "${PROJECT_SOURCE_DIR}/src/base/xio_policy.c" "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c"
        "${PROJECT_SOURCE_DIR}/src/base/xfileio.c"
        "${PROJECT_SOURCE_DIR}/src/os/win/fs_win.c"
        "${PROJECT_SOURCE_DIR}/src/os/win/dir_win.c"
        "${PROJECT_SOURCE_DIR}/src/os/win/file_read_win.c")
    if(mode STREQUAL "production")
        target_compile_definitions(test_windows_path_${mode} PRIVATE WINDOWS_PATH_PRODUCTION)
    endif()
    target_include_directories(test_windows_path_${mode} PRIVATE
        "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
    set_target_properties(test_windows_path_${mode} PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    xray_strict_warnings(test_windows_path_${mode})
    add_test(NAME windows_path_${mode} COMMAND ${XRAY_PYTHON} -X utf8
        "${CMAKE_CURRENT_LIST_DIR}/windows_path_owner/test_windows_path.py"
        $<TARGET_FILE:test_windows_path_${mode}>)
    set_tests_properties(windows_path_${mode} PROPERTIES TIMEOUT 120 COST 3)
endforeach()
