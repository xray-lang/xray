# Fuzz targets for a tree that is configured with ENABLE_FUZZING and Clang:
#
#   cmake -B build-fuzz -G Ninja -DENABLE_FUZZING=ON -DCMAKE_C_COMPILER=clang
#   cmake --build build-fuzz --target fuzz_parser fuzz_stdlib_data
#   build-fuzz/tests/fuzz/fuzz_parser SEEDS -max_len=4096 -max_total_time=60
#
# libFuzzer adds what it finds to the folder SEEDS, so give it a copy of the programs in
# tests/diff/cases and tests/compile_errors, or of data_seeds for the data parsers. With
# the name of one file a target runs that file, which reproduces a crash.
function(xray_fuzz_target name)
    add_executable(${name} ${name}.c)
    target_include_directories(${name} PRIVATE ${XRAY_COMMON_INCLUDES})
    target_link_libraries(${name} PRIVATE ${ARGN})
    target_compile_options(${name} PRIVATE -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer -g -O1)
    target_link_options(${name} PRIVATE -fsanitize=fuzzer,address,undefined)
endfunction()

xray_fuzz_target(fuzz_parser xray_compiler_parser)
xray_fuzz_target(fuzz_stdlib_data xray_lir_bytecode xray_lir_lower)
target_compile_definitions(fuzz_stdlib_data PRIVATE XRAY_FUZZ_STDLIB="${PROJECT_SOURCE_DIR}/stdlib")
