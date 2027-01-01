# Links a program against the static OpenSSL 3 exactly as a product links it:
# with nothing but the two archives. The archives of some distributions need
# compression libraries that exist there only as shared libraries.
cmake_minimum_required(VERSION 3.21)
project(static_openssl C)
set(OPENSSL_USE_STATIC_LIBS ON)
find_package(OpenSSL 3.0 REQUIRED COMPONENTS SSL Crypto)
find_package(Threads REQUIRED)
add_executable(static_openssl main.c)
target_include_directories(static_openssl PRIVATE "${OPENSSL_INCLUDE_DIR}")
target_link_libraries(static_openssl PRIVATE "${OPENSSL_SSL_LIBRARY}" "${OPENSSL_CRYPTO_LIBRARY}" Threads::Threads)
