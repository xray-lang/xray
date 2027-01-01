# The provider of TLS. A product contains it, so that the product runs on a
# machine without OpenSSL; that takes static archives which need no library
# beyond those of the C compiler.
#
# OPENSSL_USE_STATIC_LIBS=ON requires them and fails without them, OFF builds
# products without TLS. Without a choice, macOS and Linux use them when they are
# there. A shared OpenSSL is enough for the tests of the TLS transport.
set(XRAY_PRODUCT_NET_TLS OFF)
if(ENABLE_TLS AND UNIX AND NOT ENABLE_MSAN AND NOT CMAKE_CROSSCOMPILING)
    if(NOT DEFINED OPENSSL_USE_STATIC_LIBS OR OPENSSL_USE_STATIC_LIBS)
        set(_openssl_place)
        if(OPENSSL_ROOT_DIR)
            set(_openssl_place CMAKE_FLAGS "-DOPENSSL_ROOT_DIR=${OPENSSL_ROOT_DIR}")
        endif()
        try_compile(XRAY_STATIC_OPENSSL "${PROJECT_BINARY_DIR}/static-openssl"
            "${PROJECT_SOURCE_DIR}/cmake/static-openssl" static_openssl ${_openssl_place}
            OUTPUT_VARIABLE _openssl_output)
        if(NOT XRAY_STATIC_OPENSSL AND DEFINED OPENSSL_USE_STATIC_LIBS)
            message(FATAL_ERROR "No static OpenSSL 3 that links without other libraries; "
                "scripts/build_openssl.py builds one for OPENSSL_ROOT_DIR\n${_openssl_output}")
        endif()
        set(OPENSSL_USE_STATIC_LIBS "${XRAY_STATIC_OPENSSL}")
        # A build directory may remember the shared libraries of an earlier search.
        foreach(_part SSL CRYPTO)
            if(OPENSSL_USE_STATIC_LIBS AND OPENSSL_${_part}_LIBRARY AND NOT OPENSSL_${_part}_LIBRARY MATCHES "\\.a$")
                unset(OPENSSL_${_part}_LIBRARY CACHE)
            endif()
        endforeach()
    endif()
endif()
if(ENABLE_TLS)
    find_package(OpenSSL 3.0 QUIET COMPONENTS SSL Crypto)
    if(OPENSSL_USE_STATIC_LIBS AND NOT OpenSSL_FOUND)
        message(FATAL_ERROR "No static OpenSSL 3; OPENSSL_ROOT_DIR names the folder of one")
    endif()
    if(OpenSSL_FOUND AND OPENSSL_USE_STATIC_LIBS AND NOT ENABLE_MSAN)
        set(XRAY_PRODUCT_NET_TLS ON)
    endif()
endif()
if(XRAY_PRODUCT_NET_TLS)
    message(STATUS "TLS of products: OpenSSL ${OPENSSL_VERSION}, ${OPENSSL_SSL_LIBRARY}")
else()
    message(STATUS "TLS of products: none")
endif()
