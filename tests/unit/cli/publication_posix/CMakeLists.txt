xray_c_test(test_publication_posix test_publication_posix.c
    ARGS "${CMAKE_CURRENT_BINARY_DIR}/publication-posix-root" LINK xray_xir_publication
    DEFINE _POSIX_C_SOURCE=200809L TIMEOUT 120)
target_compile_options(test_publication_posix PRIVATE -Wall -Wextra -Werror -pedantic)
