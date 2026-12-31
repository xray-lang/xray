# The arguments of a test that compiles generated C with xraytest/generated_c.py.
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC" OR CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    set(XRAY_GENERATED_C_ARGS --kind msvc)
else()
    set(XRAY_GENERATED_C_ARGS --kind gnu)
endif()
list(APPEND XRAY_GENERATED_C_ARGS --compiler "${CMAKE_C_COMPILER}" --source-root "${PROJECT_SOURCE_DIR}"
    --library ${XRAY_NATIVE_RUNTIME_LINK_INPUTS}
    --msvc-runtime "$<TARGET_GENEX_EVAL:xray_native_runtime,$<TARGET_PROPERTY:xray_native_runtime,MSVC_RUNTIME_LIBRARY>>"
    ${XRAY_NATIVE_TEST_SANITIZERS})
if(ENABLE_TSAN)
    list(APPEND XRAY_GENERATED_C_ARGS --tsan)
endif()
# Tail merging by the linker would give functions of two objects one address,
# which the AddressSanitizer runtime of Clang on Windows reports.
if(ENABLE_ASAN AND CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_LINKER MATCHES "lld-link")
    list(APPEND XRAY_GENERATED_C_ARGS --lld-no-tail-merge)
endif()
