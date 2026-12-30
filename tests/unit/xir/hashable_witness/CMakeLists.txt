xray_c_test(test_hashable_witness test_hashable_witness.c NAME hashable_witness_owner LINK xray_xir_source
    DEFINE HASHABLE_LIBRARY_ROOT="${CMAKE_CURRENT_BINARY_DIR}"
        HASHABLE_STDLIB_ROOT="${CMAKE_SOURCE_DIR}/stdlib" TIMEOUT 180)
# The overlay supplies the files after the resolver canonicalizes its root directory.
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/native_stdlib")
xray_stage_windows_asan_runtime("${CMAKE_CURRENT_BINARY_DIR}")
xray_prepend_windows_asan_runtime_to_directory_tests()
