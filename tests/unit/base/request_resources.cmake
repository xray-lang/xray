# Shared focused registration; the isolated project never builds old consumers.
if(WIN32)
    set(XR_REQUEST_CLOCK "${PROJECT_SOURCE_DIR}/src/os/win/time_win.c")
else()
    set(XR_REQUEST_CLOCK "${PROJECT_SOURCE_DIR}/src/os/unix/time_unix.c")
endif()
add_library(compile_request_foundation_production OBJECT
    "${PROJECT_SOURCE_DIR}/src/base/xcompile_resources.c"
    "${PROJECT_SOURCE_DIR}/src/base/xcompile_state.c"
    "${PROJECT_SOURCE_DIR}/src/base/xcompile_request.c")
xray_c_test(test_compile_request_memory "${CMAKE_CURRENT_LIST_DIR}/test_compile_request_memory.c"
    "${PROJECT_SOURCE_DIR}/src/base/xcompile_request.c" "${XR_REQUEST_CLOCK}")
xray_c_test(test_compile_request_deadline "${CMAKE_CURRENT_LIST_DIR}/test_compile_request_deadline.c")
foreach(request_target compile_request_foundation_production test_compile_request_memory test_compile_request_deadline)
    target_include_directories(${request_target} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_compile_features(${request_target} PRIVATE c_std_11)
    if(MSVC)
        if(XR_REQUEST_SANITIZERS OR ENABLE_ASAN OR ENABLE_UBSAN)
            set_property(TARGET ${request_target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
        else()
            set_property(TARGET ${request_target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        endif()
        xray_strict_warnings(${request_target})
    else()
        target_compile_options(${request_target} PRIVATE -Wall -Wextra -Werror -pedantic)
    endif()
endforeach()
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(test_compile_request_memory PRIVATE Threads::Threads)
endif()
set_tests_properties(test_compile_request_memory test_compile_request_deadline
    PROPERTIES TIMEOUT 120)
