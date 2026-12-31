set(PACKAGE_RESOURCE_COMMON
    "${PROJECT_SOURCE_DIR}/src/base/xio_policy.c" "${PROJECT_SOURCE_DIR}/src/base/xio_refusal.c")
add_executable(test_semver_compile_resources
    "${CMAKE_CURRENT_LIST_DIR}/test_semver_compile_resources.c"
    "${PROJECT_SOURCE_DIR}/src/module/xsemver.c" ${PACKAGE_RESOURCE_COMMON})
if(WIN32)
    set(PACKAGE_RESOURCE_PLATFORM win)
else()
    set(PACKAGE_RESOURCE_PLATFORM unix)
endif()
add_executable(test_lockfile_compile_resources
    "${CMAKE_CURRENT_LIST_DIR}/test_lockfile_compile_resources.c"
    "${PROJECT_SOURCE_DIR}/src/base/xfileio.c"
    "${PROJECT_SOURCE_DIR}/src/base/xsha256.c"
    "${PROJECT_SOURCE_DIR}/src/os/${PACKAGE_RESOURCE_PLATFORM}/dir_${PACKAGE_RESOURCE_PLATFORM}.c"
    "${PROJECT_SOURCE_DIR}/src/os/${PACKAGE_RESOURCE_PLATFORM}/proc_self_${PACKAGE_RESOURCE_PLATFORM}.c"
    ${PACKAGE_RESOURCE_COMMON})
if(WIN32)
    target_link_libraries(test_lockfile_compile_resources PRIVATE userenv)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(test_lockfile_compile_resources PRIVATE Threads::Threads)
endif()
foreach(target test_semver_compile_resources test_lockfile_compile_resources)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/src/base")
    target_compile_features(${target} PRIVATE c_std_11)
    xray_strict_warnings(${target})
    if(NOT MSVC)
        target_compile_definitions(${target} PRIVATE _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE)
    endif()
endforeach()
foreach(name semver lockfile)
    add_test(NAME test_${name}_compile_resources COMMAND test_${name}_compile_resources)
    set_tests_properties(test_${name}_compile_resources PROPERTIES TIMEOUT 120)
endforeach()
