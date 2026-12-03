cmake_minimum_required(VERSION 3.21)
project(NativePackageMsvcExecution C)

if(NOT WIN32 OR NOT CMAKE_C_COMPILER_ID STREQUAL "MSVC" OR NOT CMAKE_GENERATOR STREQUAL "Ninja")
    message(FATAL_ERROR "The execution proof requires Windows MSVC and Ninja")
endif()

get_filename_component(XRAY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_executable(native_package_msvc_execution
    driver.c
    "${XRAY_ROOT}/src/app/cli/xcli_pe_scalar.c"
    "${XRAY_ROOT}/src/base/xsha256.c"
    "${XRAY_ROOT}/src/os/win/mem_win.c")
target_include_directories(native_package_msvc_execution PRIVATE "${XRAY_ROOT}/src" "${XRAY_ROOT}/include")
set_target_properties(native_package_msvc_execution PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_compile_definitions(native_package_msvc_execution PRIVATE _CRT_SECURE_NO_WARNINGS)
target_compile_options(native_package_msvc_execution PRIVATE /utf-8 /W4 /WX /experimental:c11atomics)
target_link_libraries(native_package_msvc_execution PRIVATE kernel32)
