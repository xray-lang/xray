add_executable(test_native_managed_public managed_public_client.c)
target_link_libraries(test_native_managed_public PRIVATE xray_native_runtime)
set_target_properties(test_native_managed_public PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_managed_public PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_managed_public PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_options(test_native_managed_public PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_managed_public COMMAND test_native_managed_public)
set_tests_properties(native_managed_public PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 30)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
    add_executable(test_native_cxx_linkage cxx_linkage.cpp)
    target_link_libraries(test_native_cxx_linkage PRIVATE xray_native_runtime)
    if(TARGET xray_native_tls_client)
        target_compile_definitions(test_native_cxx_linkage PRIVATE XRAY_TEST_NATIVE_TLS=1)
        target_link_libraries(test_native_cxx_linkage PRIVATE xray_native_tls_client)
    endif()
    add_test(NAME native_cxx_linkage COMMAND test_native_cxx_linkage)
    set_tests_properties(native_cxx_linkage PROPERTIES LABELS "unit;native-runtime" TIMEOUT 30)
endif()

add_executable(test_native_host_directory test_host_directory.c)
target_link_libraries(test_native_host_directory PRIVATE xray_native_runtime)
target_include_directories(test_native_host_directory PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_host_directory PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_host_directory PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_host_directory PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_options(test_native_host_directory PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_host_directory COMMAND test_native_host_directory)
set_tests_properties(native_host_directory PROPERTIES LABELS "unit;native-runtime;ownership;filesystem" TIMEOUT 30)

add_executable(test_native_host_pipe_wait test_host_pipe_wait.c)
target_link_libraries(test_native_host_pipe_wait PRIVATE xray_native_runtime)
target_include_directories(test_native_host_pipe_wait PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
set_target_properties(test_native_host_pipe_wait PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_host_pipe_wait PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_host_pipe_wait PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_options(test_native_host_pipe_wait PRIVATE -Wall -Wextra -Werror -pedantic)
    target_compile_definitions(test_native_host_pipe_wait PRIVATE _POSIX_C_SOURCE=200809L)
endif()
add_test(NAME native_host_pipe_wait COMMAND test_native_host_pipe_wait)
set_tests_properties(native_host_pipe_wait PROPERTIES LABELS "unit;native-runtime;ownership;concurrency" TIMEOUT 30 ENVIRONMENT "XRAY_WORKERS=1")

if(WIN32)
    add_executable(test_native_host_process test_host_process.c)
    target_link_libraries(test_native_host_process PRIVATE xray_native_runtime)
    target_include_directories(test_native_host_process PRIVATE "${PROJECT_SOURCE_DIR}/src")
    set_target_properties(test_native_host_process PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
    if(MSVC)
        target_compile_options(test_native_host_process PRIVATE /W4 /WX /utf-8)
        if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
            target_compile_options(test_native_host_process PRIVATE /experimental:c11atomics)
        endif()
    else()
        target_compile_options(test_native_host_process PRIVATE -Wall -Wextra -Werror -pedantic)
    endif()
    add_test(NAME native_host_process COMMAND test_native_host_process)
    set_tests_properties(native_host_process PROPERTIES LABELS "unit;native-runtime;ownership;process" TIMEOUT 30 ENVIRONMENT "XRAY_WORKERS=1")
endif()

set(managed_public_provider gnu)
if(MSVC)
    set(managed_public_provider msvc)
endif()
add_test(NAME native_managed_public_native COMMAND ${XRAY_PYTHON} "${CMAKE_CURRENT_SOURCE_DIR}/test_managed_public_native.py"
    --compiler "${CMAKE_C_COMPILER}" --kind "${managed_public_provider}"
    --source "${PROJECT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/managed-public")
set_tests_properties(native_managed_public_native PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 30)

add_executable(test_native_capture_backing test_capture_backing.c
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_place.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_backing_types.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_map_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_channel.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_plan.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_capture_backing.c")
target_include_directories(test_native_capture_backing PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
set_target_properties(test_native_capture_backing PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_capture_backing PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_capture_backing PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_definitions(test_native_capture_backing PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(test_native_capture_backing PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_capture_backing COMMAND test_native_capture_backing)
set_tests_properties(native_capture_backing PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 30)

add_executable(test_native_value_plan test_value_plan.c
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_backing_types.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_channel.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_plan.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_image.c")
target_include_directories(test_native_value_plan PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
set_target_properties(test_native_value_plan PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_value_plan PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_value_plan PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_definitions(test_native_value_plan PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(test_native_value_plan PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_value_plan COMMAND test_native_value_plan)
set_tests_properties(native_value_plan PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 30)

add_executable(test_native_class_identity test_class_identity.c)
target_link_libraries(test_native_class_identity PRIVATE xray_native_runtime)
target_include_directories(test_native_class_identity PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
set_target_properties(test_native_class_identity PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_class_identity PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_class_identity PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_options(test_native_class_identity PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_class_identity COMMAND test_native_class_identity)
set_tests_properties(native_class_identity PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 30)

add_executable(test_native_managed_status test_managed_status.c
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_place.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_backing_types.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_channel.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_plan.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_ops.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_status.c")
target_include_directories(test_native_managed_status PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
set_target_properties(test_native_managed_status PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_managed_status PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_managed_status PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_definitions(test_native_managed_status PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(test_native_managed_status PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_managed_status COMMAND test_native_managed_status)
set_tests_properties(native_managed_status PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 30)

add_executable(test_native_place test_place.c
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_place.c")
target_include_directories(test_native_place PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
set_target_properties(test_native_place PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_place PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_place PRIVATE /experimental:c11atomics)
    endif()
else()
    find_package(Threads REQUIRED)
    # The owner lock's waiting side lives with the POSIX thread primitives.
    target_sources(test_native_place PRIVATE "${PROJECT_SOURCE_DIR}/src/os/unix/thread_unix.c")
    target_link_libraries(test_native_place PRIVATE Threads::Threads)
    target_compile_definitions(test_native_place PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(test_native_place PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_place COMMAND test_native_place)
set_tests_properties(native_place PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 30)

add_executable(test_native_array_slice test_array_slice.c)
target_link_libraries(test_native_array_slice PRIVATE xray_native_runtime)
target_include_directories(test_native_array_slice PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_array_slice PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_array_slice PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_array_slice PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_options(test_native_array_slice PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_array_slice COMMAND test_native_array_slice)
set_tests_properties(native_array_slice PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 30)

add_executable(test_native_string_backing_ops test_string_backing_ops.c
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_place.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_backing_types.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing_ops.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_channel.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_plan.c")
target_include_directories(test_native_string_backing_ops PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
set_target_properties(test_native_string_backing_ops PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_string_backing_ops PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_string_backing_ops PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_definitions(test_native_string_backing_ops PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(test_native_string_backing_ops PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_string_backing_ops COMMAND test_native_string_backing_ops)
set_tests_properties(native_string_backing_ops PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 30)

add_executable(test_native_backing test_backing.c
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_place.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_backing_types.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_channel.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_plan.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_ops.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_map_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_set_backing.c")
target_include_directories(test_native_backing PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
set_target_properties(test_native_backing PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_backing PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_backing PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_definitions(test_native_backing PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(test_native_backing PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_backing COMMAND test_native_backing)
set_tests_properties(native_backing PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 30)

add_executable(test_native_managed_kernel test_managed_kernel.c)
target_link_libraries(test_native_managed_kernel PRIVATE xray_native_runtime)
if(WIN32)
    target_sources(test_native_managed_kernel PRIVATE "${PROJECT_SOURCE_DIR}/src/os/win/thread_win.c")
else()
    find_package(Threads REQUIRED)
    target_sources(test_native_managed_kernel PRIVATE "${PROJECT_SOURCE_DIR}/src/os/unix/thread_unix.c")
    target_link_libraries(test_native_managed_kernel PRIVATE Threads::Threads)
    target_compile_definitions(test_native_managed_kernel PRIVATE _POSIX_C_SOURCE=200809L)
endif()
target_include_directories(test_native_managed_kernel PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
set_target_properties(test_native_managed_kernel PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_managed_kernel PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_managed_kernel PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_options(test_native_managed_kernel PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_managed_kernel COMMAND test_native_managed_kernel)
set_tests_properties(native_managed_kernel PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 30)

add_executable(test_native_managed_root test_managed_root.c)
target_link_libraries(test_native_managed_root PRIVATE xray_native_runtime)
target_include_directories(test_native_managed_root PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
set_target_properties(test_native_managed_root PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_managed_root PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_managed_root PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_options(test_native_managed_root PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_managed_root COMMAND test_native_managed_root)
set_tests_properties(native_managed_root PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 30)

set(native_runtime_clients)
add_executable(test_native_f64_i64_conversion test_f64_i64_conversion.c)
target_link_libraries(test_native_f64_i64_conversion PRIVATE xray_lir_bytecode xray_lir_c xray_native_runtime)
target_include_directories(test_native_f64_i64_conversion PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_f64_i64_conversion PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_f64_i64_conversion PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_native_f64_i64_conversion PRIVATE -Wall -Wextra -Werror -pedantic)
    target_link_libraries(test_native_f64_i64_conversion PRIVATE m)
endif()
add_test(NAME native_f64_i64_conversion COMMAND test_native_f64_i64_conversion)
set_tests_properties(native_f64_i64_conversion PROPERTIES LABELS "unit;native-runtime;float" TIMEOUT 30)
add_executable(test_native_atomic_f64 test_atomic_f64.c)
target_link_libraries(test_native_atomic_f64 PRIVATE xray_lir_bytecode xray_native_runtime)
target_include_directories(test_native_atomic_f64 PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_atomic_f64 PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_atomic_f64 PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_native_atomic_f64 PRIVATE -Wall -Wextra -Werror -pedantic)
    target_link_libraries(test_native_atomic_f64 PRIVATE m)
endif()
add_test(NAME native_atomic_f64 COMMAND test_native_atomic_f64)
set_tests_properties(native_atomic_f64 PROPERTIES LABELS "unit;native-runtime;concurrency;float" TIMEOUT 30)
add_executable(test_native_f64_text test_f64_text.c)
target_link_libraries(test_native_f64_text PRIVATE xray_lir_bytecode xray_native_runtime)
target_include_directories(test_native_f64_text PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_f64_text PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_f64_text PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_native_f64_text PRIVATE -Wall -Wextra -Werror -pedantic)
    target_link_libraries(test_native_f64_text PRIVATE m)
endif()
add_test(NAME native_f64_text COMMAND test_native_f64_text)
set_tests_properties(native_f64_text PROPERTIES LABELS "unit;native-runtime;ownership;float" TIMEOUT 30)
add_executable(test_native_module_state test_module_state.c
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_module_state.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_capture_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_managed_root.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_place.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_channel.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_plan.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_value_image.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_backing_types.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_string_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_map_backing.c"
    "${PROJECT_SOURCE_DIR}/src/runtime/native/xnative_array_ops.c")
target_include_directories(test_native_module_state PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
set_target_properties(test_native_module_state PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_module_state PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_module_state PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_definitions(test_native_module_state PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(test_native_module_state PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_module_state_owner COMMAND test_native_module_state)
set_tests_properties(native_module_state_owner PROPERTIES LABELS "unit;native-runtime;fast" TIMEOUT 30)

add_executable(test_native_locations test_locations.c)
target_link_libraries(test_native_locations PRIVATE xray_native_runtime)
target_include_directories(test_native_locations PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_locations PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_locations PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_native_locations PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_location_owner COMMAND test_native_locations)
set_tests_properties(native_location_owner PROPERTIES LABELS "unit;native-runtime;fast" TIMEOUT 10)

add_executable(test_native_execution test_execution.c)
# Standalone kernels still compile their own owner implementation. Complete
# their host storage references from the production archive.
foreach(target test_native_capture_backing test_native_value_plan test_native_managed_status
        test_native_string_backing_ops test_native_backing test_native_module_state)
    target_link_libraries(${target} PRIVATE xray_native_runtime)
endforeach()
target_link_libraries(test_native_execution PRIVATE xray_native_runtime)
target_include_directories(test_native_execution PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_execution PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_execution PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_execution PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_options(test_native_execution PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_execution_scope COMMAND test_native_execution)
set_tests_properties(native_execution_scope PROPERTIES LABELS "unit;native-runtime;fast" TIMEOUT 10)
if(WIN32)
    add_test(NAME native_realpath_projection COMMAND test_native_execution --realpath-projection)
    set_tests_properties(native_realpath_projection PROPERTIES
        LABELS "unit;native-runtime;ownership;filesystem" TIMEOUT 30)
endif()

add_executable(test_native_execution_allocations test_execution.c)
target_compile_definitions(test_native_execution_allocations PRIVATE XR_NATIVE_VALUE_ALLOCATIONS=1)
target_link_libraries(test_native_execution_allocations PRIVATE xray_native_runtime)
target_include_directories(test_native_execution_allocations PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_execution_allocations PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_execution_allocations PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_execution_allocations PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_options(test_native_execution_allocations PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_execution_string_allocations COMMAND test_native_execution_allocations)
set_tests_properties(native_execution_string_allocations PROPERTIES LABELS "unit;native-runtime;ownership;fault-injection" TIMEOUT 30)

foreach(kind RANGE 0 9)
    set(client "test_native_runtime_${kind}")
    add_executable(${client} client.c)
    target_compile_definitions(${client} PRIVATE MAP_KIND=${kind})
    target_link_libraries(${client} PRIVATE xray_native_runtime)
    target_include_directories(${client} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    set_target_properties(${client} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(${client} PRIVATE /W4 /WX /utf-8)
    else()
        target_compile_options(${client} PRIVATE -Wall -Wextra -Werror -pedantic)
    endif()
    list(APPEND native_runtime_clients ${client})
endforeach()
add_custom_target(test_native_runtime_clients DEPENDS ${native_runtime_clients})

# These targets must fail at the real link boundary; they are never in ALL.
add_executable(test_native_runtime_missing EXCLUDE_FROM_ALL link_client.c)
target_link_libraries(test_native_runtime_missing PRIVATE xray_native_runtime)
add_executable(test_native_runtime_duplicate EXCLUDE_FROM_ALL link_client.c map.c map_duplicate.c)
target_link_libraries(test_native_runtime_duplicate PRIVATE xray_native_runtime)

add_test(NAME native_runtime_failure_symbols
    COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/check_failure_symbols.py"
        "$<TARGET_FILE:xray_native_runtime>" "${_native_link_archive}" "$<TARGET_FILE:xray>"
        "${CMAKE_CURRENT_BINARY_DIR}/results-failure-symbols")
set_tests_properties(native_runtime_failure_symbols PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 200)

foreach(suite output failures link_contract)
    add_test(NAME native_runtime_${suite}
        COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/check_runtime.py"
            --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS} --suite ${suite} --build "${CMAKE_BINARY_DIR}"
            --clients "$<TARGET_FILE:test_native_runtime_0>" "$<TARGET_FILE:test_native_runtime_1>"
                "$<TARGET_FILE:test_native_runtime_2>" "$<TARGET_FILE:test_native_runtime_3>"
                "$<TARGET_FILE:test_native_runtime_4>" "$<TARGET_FILE:test_native_runtime_5>"
                "$<TARGET_FILE:test_native_runtime_6>" "$<TARGET_FILE:test_native_runtime_7>"
                "$<TARGET_FILE:test_native_runtime_8>" "$<TARGET_FILE:test_native_runtime_9>"
            --logs "${CMAKE_CURRENT_BINARY_DIR}/results-${suite}")
    set_tests_properties(native_runtime_${suite} PROPERTIES
        LABELS "unit;native-runtime;fast" TIMEOUT 90 RUN_SERIAL TRUE)
endforeach()

add_executable(test_native_clock test_clock.c)
target_link_libraries(test_native_clock PRIVATE xray_lir_bytecode xray_lir_lower xray_lir_c)
target_include_directories(test_native_clock PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_clock PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_clock PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_native_clock PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_clock_scope COMMAND test_native_clock)
set_tests_properties(native_clock_scope PROPERTIES LABELS "unit;native-runtime;fast" TIMEOUT 30)
add_test(NAME native_clock_standalone
    COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/check_runtime.py"
        --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS} --suite clock --build "${CMAKE_BINARY_DIR}" --clients "$<TARGET_FILE:test_native_clock>"
        --logs "${CMAKE_CURRENT_BINARY_DIR}/results-clock")
set_tests_properties(native_clock_standalone PROPERTIES LABELS "unit;native-runtime;fast" TIMEOUT 30)

add_test(NAME native_offset_scope COMMAND test_native_clock offset)
set_tests_properties(native_offset_scope PROPERTIES LABELS "unit;native-runtime;fast" TIMEOUT 30)
add_test(NAME native_schedule_scope COMMAND test_native_clock schedule)
set_tests_properties(native_schedule_scope PROPERTIES LABELS "unit;native-runtime;fast" TIMEOUT 30)

# Supply the scheduler test's gated hostname entry point and the real OS
# implementation in the test executable. Production keeps its original symbol.
set(sched_resolver_provider "${PROJECT_SOURCE_DIR}/src/os/os_net_resolve.c")
set_property(SOURCE "${sched_resolver_provider}" PROPERTY COMPILE_DEFINITIONS
    xr_os_resolve_hostname=xr_test_os_resolve_hostname)
if(NOT WIN32)
    set_property(SOURCE "${sched_resolver_provider}" APPEND PROPERTY COMPILE_DEFINITIONS
        _POSIX_C_SOURCE=200809L)
endif()
set(sched_thread_provider "${PROJECT_SOURCE_DIR}/src/os/unix/thread_unix.c")
if(WIN32)
    set(sched_thread_provider "${PROJECT_SOURCE_DIR}/src/os/win/thread_win.c")
endif()
set_property(SOURCE "${sched_thread_provider}" PROPERTY COMPILE_DEFINITIONS
    xr_thread_create_ex=xr_test_thread_create_ex)
add_executable(test_native_sched_tasks test_sched_tasks.c test_sched_resolver.c "${sched_resolver_provider}"
    "${sched_thread_provider}")
target_link_libraries(test_native_sched_tasks PRIVATE xray_native_runtime)
target_include_directories(test_native_sched_tasks PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_sched_tasks PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_sched_tasks PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_native_sched_tasks PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_sched_tasks COMMAND test_native_sched_tasks)
set_tests_properties(native_sched_tasks PROPERTIES TIMEOUT 30 LABELS "unit;native-runtime;concurrency")
add_test(NAME native_sched_parallel_reduce COMMAND test_native_sched_tasks --parallel-reduce)
set_tests_properties(native_sched_parallel_reduce PROPERTIES TIMEOUT 30 LABELS "unit;native-runtime;concurrency")
add_test(NAME native_sched_parallel_map_string COMMAND test_native_sched_tasks --parallel-map-string)
set_tests_properties(native_sched_parallel_map_string PROPERTIES TIMEOUT 30 LABELS "unit;native-runtime;concurrency;ownership")
add_test(NAME native_sched_parallel_map_into COMMAND test_native_sched_tasks --parallel-map-into)
set_tests_properties(native_sched_parallel_map_into PROPERTIES TIMEOUT 30 LABELS "unit;native-runtime;concurrency;ownership")
add_test(NAME native_sched_resolver COMMAND test_native_sched_tasks --resolver)
set_tests_properties(native_sched_resolver PROPERTIES TIMEOUT 30 LABELS "unit;native-runtime;concurrency")
set(sched_connect_provider "${PROJECT_SOURCE_DIR}/src/os/os_net_connect.c")
if(WIN32)
    set(sched_connect_provider "${PROJECT_SOURCE_DIR}/src/os/win/net_connect_win.c")
endif()
set_property(SOURCE "${sched_connect_provider}" PROPERTY COMPILE_DEFINITIONS xr_os_connect_open=xr_test_os_connect_open)
set(sched_listener_provider "${PROJECT_SOURCE_DIR}/src/os/os_net_listener.c")
set_property(SOURCE "${sched_listener_provider}" PROPERTY COMPILE_DEFINITIONS xr_os_listener_open=xr_test_os_listener_open)
set(sched_accept_provider "${PROJECT_SOURCE_DIR}/src/os/os_net_accept.c")
set_property(SOURCE "${sched_accept_provider}" PROPERTY COMPILE_DEFINITIONS
    xr_os_accept_await=xr_test_os_accept_await xr_os_accept_poller_wait=xr_test_os_accept_poller_wait)
set(sched_udp_provider "${PROJECT_SOURCE_DIR}/src/os/os_net_udp.c")
set_property(SOURCE "${sched_udp_provider}" PROPERTY COMPILE_DEFINITIONS xr_os_udp_send=xr_test_os_udp_send)
add_executable(test_native_connect test_native_connect.c test_native_listener.c "${sched_udp_provider}"
    "${sched_listener_provider}" "${sched_connect_provider}" "${sched_accept_provider}")
target_link_libraries(test_native_connect PRIVATE xray_native_runtime)
target_include_directories(test_native_connect PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_connect PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_connect PRIVATE /W4 /WX /utf-8)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(test_native_connect PRIVATE /experimental:c11atomics)
    endif()
else()
    target_compile_options(test_native_connect PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
if(UNIX)
    target_compile_definitions(test_native_connect PRIVATE _POSIX_C_SOURCE=200809L)
    target_sources(test_native_connect PRIVATE test_native_exec_fd.c)
    target_link_libraries(test_native_connect PRIVATE xray_toolchain_process)
endif()
add_test(NAME native_connect COMMAND test_native_connect)
add_test(NAME native_tcp_duplex COMMAND test_native_connect --tcp-duplex)
add_test(NAME native_listener_publication COMMAND test_native_connect --published-listener)
add_test(NAME native_udp_receive_ipv4 COMMAND test_native_connect --udp-receive-v4)
add_test(NAME native_udp_receive_ipv6 COMMAND test_native_connect --udp-receive-v6)
set_tests_properties(native_listener_publication native_udp_receive_ipv4 native_udp_receive_ipv6 PROPERTIES
    TIMEOUT 30 LABELS "unit;native-runtime;concurrency;ownership")
set_tests_properties(native_udp_receive_ipv6 PROPERTIES SKIP_RETURN_CODE 77)
set_tests_properties(native_connect native_tcp_duplex PROPERTIES TIMEOUT 30 LABELS "unit;native-runtime;concurrency")
add_executable(test_native_udp_multicast test_native_udp_multicast.c)
target_link_libraries(test_native_udp_multicast PRIVATE xray_native_runtime)
target_include_directories(test_native_udp_multicast PRIVATE "${PROJECT_SOURCE_DIR}/src")
set_target_properties(test_native_udp_multicast PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_udp_multicast PRIVATE /W4 /WX /utf-8)
else()
    target_compile_definitions(test_native_udp_multicast PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(test_native_udp_multicast PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_udp_multicast COMMAND test_native_udp_multicast)
set_tests_properties(native_udp_multicast PROPERTIES TIMEOUT 10 LABELS "unit;native-runtime;ownership")
add_executable(test_net_readiness test_net_readiness.c)
target_include_directories(test_net_readiness PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(test_net_readiness PRIVATE xray_native_runtime)
set_target_properties(test_net_readiness PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_net_readiness PRIVATE /W4 /WX /utf-8)
else()
    target_compile_definitions(test_net_readiness PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(test_net_readiness PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_net_readiness COMMAND test_net_readiness)
set_tests_properties(native_net_readiness PROPERTIES TIMEOUT 20 LABELS "unit;native-runtime;concurrency")
if(TARGET xray_os_tls_client)
    add_executable(test_os_tls_client test_os_tls_client.c)
    target_include_directories(test_os_tls_client PRIVATE "${PROJECT_SOURCE_DIR}/src")
    if(TARGET xray_native_tls_sdk)
        add_dependencies(test_os_tls_client xray_native_tls_sdk)
        target_include_directories(test_os_tls_client PRIVATE "${PROJECT_SOURCE_DIR}/include" "${OPENSSL_INCLUDE_DIR}")
        target_link_libraries(test_os_tls_client PRIVATE ${XRAY_NATIVE_RUNTIME_LINK_INPUTS})
    else()
        target_link_libraries(test_os_tls_client PRIVATE xray_native_tls_client)
    endif()
    set_target_properties(test_os_tls_client PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(test_os_tls_client PRIVATE /W4 /WX /utf-8)
        target_compile_definitions(test_os_tls_client PRIVATE _CRT_SECURE_NO_WARNINGS)
        if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
            target_compile_options(test_os_tls_client PRIVATE /experimental:c11atomics)
        endif()
    else()
        target_compile_options(test_os_tls_client PRIVATE -Wall -Wextra -Werror -pedantic)
    endif()
    add_test(NAME native_tls_client COMMAND ${XRAY_PYTHON}
        "${CMAKE_CURRENT_SOURCE_DIR}/test_os_tls_client.py" $<TARGET_FILE:test_os_tls_client>)
    set_tests_properties(native_tls_client PROPERTIES TIMEOUT 45 LABELS "unit;native-runtime;tls")
endif()
# The thread limit scaled down to 64, growing by 64 up to 256: one call past
# the first limit stalls until the limit grows, without thousands of threads.
add_test(NAME native_sched_blocking_scaled COMMAND test_native_sched_tasks --blocking-scaled-growth)
set_tests_properties(native_sched_blocking_scaled PROPERTIES TIMEOUT 30 LABELS "unit;native-runtime;concurrency"
    PASS_REGULAR_EXPRESSION "^scaled blocking growth: 65 blocked calls, 66 concurrent executor threads\n$")
add_test(NAME native_sched_task_exit COMMAND "${XRAY_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/test_sched_task_exit.py"
    "$<TARGET_FILE:test_native_sched_tasks>")
set_tests_properties(native_sched_task_exit PROPERTIES TIMEOUT 30 LABELS "unit;native-runtime;concurrency")

add_executable(test_native_channel_endpoints test_channel_endpoints.c test_channel_rendezvous.c
    test_channel_task_wait.c test_channel_timeout.c test_channel_i64_suspend.c test_channel_byte_suspend.c)
target_include_directories(test_native_channel_endpoints PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(test_native_channel_endpoints PRIVATE xray_native_runtime)
add_test(NAME native_channel_endpoints COMMAND test_native_channel_endpoints)
set_tests_properties(native_channel_endpoints PROPERTIES LABELS "unit;native-runtime;channel;ownership" TIMEOUT 30)

add_executable(test_native_parallel_plan test_parallel_plan.c)
target_include_directories(test_native_parallel_plan PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(test_native_parallel_plan PRIVATE xray_native_runtime)
set_target_properties(test_native_parallel_plan PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(test_native_parallel_plan PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_native_parallel_plan PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
add_test(NAME native_sched_parallel_plan COMMAND test_native_parallel_plan)
set_tests_properties(native_sched_parallel_plan PROPERTIES TIMEOUT 30 LABELS "unit;native-runtime;concurrency;ownership")

add_executable(test_native_sched_timers test_sched_timers.c)
target_include_directories(test_native_sched_timers PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(test_native_sched_timers PRIVATE xray_native_runtime)
add_test(NAME native_sched_timers COMMAND test_native_sched_timers)
set_tests_properties(native_sched_timers PROPERTIES LABELS "unit;native-runtime;scheduler;timer" TIMEOUT 30)

if(WIN32)
    # The Unix runtime already carries the process and pipe providers.
    add_library(native_test_process STATIC "${PROJECT_SOURCE_DIR}/src/os/win/proc_win.c"
        "${PROJECT_SOURCE_DIR}/src/os/win/pipe_win.c")
    target_include_directories(native_test_process PRIVATE "${PROJECT_SOURCE_DIR}/src")
    foreach(target test_native_clock test_native_host_directory test_native_execution test_native_execution_allocations
            test_native_sched_tasks test_native_channel_endpoints test_native_managed_root test_native_parallel_plan
            test_native_host_pipe_wait test_native_host_process test_native_sched_timers test_native_f64_i64_conversion)
        target_link_libraries(${target} PRIVATE native_test_process)
    endforeach()
endif()
# These forged inputs violate compiler proofs. Run each in its own process
# and require its precise invariant diagnostic, including under sanitizers.
if(XR_XIR_PARANOID)
    function(xray_proven_rejections target count)
        add_test(NAME ${target}_proof_rejections COMMAND ${XRAY_PYTHON}
            "${CMAKE_CURRENT_SOURCE_DIR}/check_proven_rejections.py" "$<TARGET_FILE:${target}>" ${count})
        set_tests_properties(${target}_proof_rejections PROPERTIES LABELS "unit;native-runtime;ownership" TIMEOUT 60)
    endfunction()
    xray_proven_rejections(test_native_backing 20)
    xray_proven_rejections(test_native_class_identity 2)
    xray_proven_rejections(test_native_capture_backing 4)
    xray_proven_rejections(test_native_value_plan 11)
    xray_proven_rejections(test_native_connect 13)
    if(TARGET test_os_tls_client)
        xray_proven_rejections(test_os_tls_client 5)
    endif()
    xray_proven_rejections(test_native_module_state 16)
    xray_proven_rejections(test_lir_state_projection 1)
    xray_proven_rejections(test_lir_value_image 377)
    xray_proven_rejections(test_lir_value_layout 49)
    xray_proven_rejections(test_xir_channel_select 2)
    xray_proven_rejections(test_native_execution 12)
    xray_proven_rejections(test_native_sched_tasks 3)
endif()

# Each case states its processor count: one unless it asks for more before
# its first task. Without this the count would follow the host's CPUs.
get_property(native_runtime_tests DIRECTORY PROPERTY TESTS)
set_property(TEST ${native_runtime_tests} APPEND PROPERTY ENVIRONMENT "XRAY_WORKERS=1")

add_test(NAME native_execution_pipe_workers COMMAND test_native_execution --pipe-workers)
set_tests_properties(native_execution_pipe_workers PROPERTIES LABELS "unit;native-runtime;ownership;concurrency"
    TIMEOUT 30 ENVIRONMENT "XRAY_WORKERS=4")
