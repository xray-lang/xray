# Sanitizer builds run every test several times slower than an ordinary build.
# Each test registers the limit an ordinary build needs; this pass runs once,
# after every directory has registered its tests, and multiplies each limit by
# XR_TEST_TIMEOUT_SCALE. It also hands the factor to each test, where the shared
# process helpers apply it to the limit of every command they run. Nothing else
# scales a limit, so none is scaled twice or left at the ordinary value.

function(xray_scale_directory_test_timeouts directory)
    get_property(_xray_tests DIRECTORY "${directory}" PROPERTY TESTS)
    foreach(_xray_test IN LISTS _xray_tests)
        get_property(_xray_timeout TEST "${_xray_test}" DIRECTORY "${directory}"
            PROPERTY TIMEOUT)
        # get_property unsets the variable when the test has no TIMEOUT, and
        # if() reads an unset name as a literal string, so compare the value.
        if(NOT "${_xray_timeout}" STREQUAL "")
            math(EXPR _xray_timeout "${_xray_timeout} * ${XR_TEST_TIMEOUT_SCALE}")
            set_property(TEST "${_xray_test}" DIRECTORY "${directory}"
                PROPERTY TIMEOUT "${_xray_timeout}")
        endif()
        set_property(TEST "${_xray_test}" DIRECTORY "${directory}" APPEND
            PROPERTY ENVIRONMENT_MODIFICATION
            "XRAY_TEST_TIMEOUT_SCALE=set:${XR_TEST_TIMEOUT_SCALE}")
    endforeach()
    get_property(_xray_children DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach(_xray_child IN LISTS _xray_children)
        xray_scale_directory_test_timeouts("${_xray_child}")
    endforeach()
endfunction()

function(xray_scale_test_timeouts)
    if(XR_TEST_TIMEOUT_SCALE EQUAL 1)
        return()
    endif()
    # Test properties of another directory are reachable only from CMake 3.28.
    # Ordinary builds never scale and keep the project's older floor.
    if(CMAKE_VERSION VERSION_LESS "3.28")
        message(FATAL_ERROR
            "Sanitizer builds scale every test timeout and need CMake 3.28 or newer")
    endif()
    xray_scale_directory_test_timeouts("${CMAKE_SOURCE_DIR}")
endfunction()
