add_executable(test_xir_typed_body test_body.c)
target_link_libraries(test_xir_typed_body PRIVATE xray_xir_source)
target_include_directories(test_xir_typed_body PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_compile_definitions(test_xir_typed_body PRIVATE XR_MAP_LIBRARY_ROOT="${CMAKE_CURRENT_BINARY_DIR}")

add_executable(test_xir_typed_tuple_control test_tuple_source_control.c)
add_executable(test_xir_typed_nominal_control test_nominal_source_control.c)
add_executable(test_xir_source_formula test_source_formula.c)
target_link_libraries(test_xir_source_formula PRIVATE xray_xir_source)
target_include_directories(test_xir_source_formula PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(test_xir_typed_nominal_control PRIVATE xray_xir_source)
target_include_directories(test_xir_typed_nominal_control PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(test_xir_typed_tuple_control PRIVATE xray_xir_source)
target_include_directories(test_xir_typed_tuple_control PRIVATE "${PROJECT_SOURCE_DIR}/src")



foreach(target test_xir_typed_body test_xir_typed_tuple_control test_xir_typed_nominal_control test_xir_source_formula)
    set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -pedantic)
    endif()
endforeach()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/empty-stdlib")
add_test(NAME xir_typed_body COMMAND test_xir_typed_body)
add_test(NAME xir_source_formula COMMAND test_xir_source_formula)
set_tests_properties(xir_source_formula PROPERTIES TIMEOUT 30 LABELS "unit;xir;source;ownership;resources")
set_tests_properties(xir_typed_body PROPERTIES TIMEOUT 120
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" LABELS "unit;xir;types;ownership;sdk")
# Some thousand compilations that fail at an allocation or are cancelled.
set(XRAY_NAMED_SOURCE_PARTS 4)
math(EXPR XRAY_NAMED_SOURCE_LAST "${XRAY_NAMED_SOURCE_PARTS} - 1")
foreach(part RANGE ${XRAY_NAMED_SOURCE_LAST})
    add_test(NAME xir_typed_named_sources_${part}
        COMMAND test_xir_typed_body --named-sources ${part} ${XRAY_NAMED_SOURCE_PARTS})
    set_tests_properties(xir_typed_named_sources_${part} PROPERTIES TIMEOUT 120
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" LABELS "unit;xir;types;source;ownership;resources")
endforeach()
add_test(NAME xir_typed_derived_allocations COMMAND test_xir_typed_body --derived-allocations)
set_tests_properties(xir_typed_derived_allocations PROPERTIES TIMEOUT 120
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" LABELS "unit;xir;source;ownership;resources")
add_test(NAME xir_typed_derived_classes COMMAND ${XRAY_PYTHON} -B -X utf8
    "${CMAKE_CURRENT_SOURCE_DIR}/test_derived_classes.py" "$<TARGET_FILE:xray>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(xir_typed_derived_classes PROPERTIES TIMEOUT 120 LABELS "unit;xir;vm;native;ownership")
add_test(NAME xir_typed_reexport_allocations COMMAND test_xir_typed_body --reexport-allocations)
set_tests_properties(xir_typed_reexport_allocations PROPERTIES TIMEOUT 120
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" LABELS "unit;xir;types;source;ownership;resources")
add_test(NAME xir_typed_tuple_source_control COMMAND test_xir_typed_tuple_control "${CMAKE_CURRENT_SOURCE_DIR}/tuple_contracts.xr")
set_tests_properties(xir_typed_tuple_source_control PROPERTIES TIMEOUT 120 LABELS "unit;xir;types;source;ctfe;ownership;resources")
add_test(NAME xir_typed_nominal_source_control COMMAND test_xir_typed_nominal_control "${CMAKE_CURRENT_SOURCE_DIR}/nominal_contracts.xr")
set_tests_properties(xir_typed_nominal_source_control PROPERTIES TIMEOUT 120 LABELS "unit;xir;types;source;ctfe;ownership;resources")
add_test(NAME test_nullable_struct_field COMMAND ${XRAY_PYTHON} -B -X utf8
    "${PROJECT_SOURCE_DIR}/tests/unit/xir/nullable_field/verify.py" "$<TARGET_FILE:xray>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(test_nullable_struct_field PROPERTIES TIMEOUT 120 LABELS "unit;xir;vm;native")

xray_stage_windows_asan_runtime("${CMAKE_CURRENT_BINARY_DIR}")
xray_prepend_windows_asan_runtime_to_directory_tests()
