# Process-owner coverage shares the production process library.

if(NOT WIN32)
    return()
endif()
include("${PROJECT_SOURCE_DIR}/src/app/toolchain/xir_process.cmake")
add_executable(test_toolchain_process_owned
    "${CMAKE_CURRENT_LIST_DIR}/test_toolchain_process_owned.c"
    "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c"
    "${PROJECT_SOURCE_DIR}/src/base/xutf8.c"
    "${PROJECT_SOURCE_DIR}/src/os/win/proc_self_win.c"
    "${PROJECT_SOURCE_DIR}/src/os/win/time_win.c")
add_dependencies(test_toolchain_process_owned xray_toolchain_process)
target_link_libraries(test_toolchain_process_owned PRIVATE userenv)
foreach(t test_toolchain_process_owned)
    target_include_directories(${t} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_compile_features(${t} PRIVATE c_std_11)
    target_compile_definitions(${t} PRIVATE NDEBUG)
    xray_strict_warnings(${t})
endforeach()
add_test(NAME test_toolchain_process_owned COMMAND test_toolchain_process_owned)
set_tests_properties(test_toolchain_process_owned PROPERTIES LABELS "toolchain" TIMEOUT 120)
add_test(NAME test_toolchain_process_hidden_environment COMMAND test_toolchain_process_owned --hidden-env-parent)
set_tests_properties(test_toolchain_process_hidden_environment PROPERTIES LABELS "toolchain" TIMEOUT 120)
