add_executable(test_xir_root_effects ${CMAKE_CURRENT_LIST_DIR}/test_xir_root_effects.c)
target_include_directories(test_xir_root_effects PRIVATE ${XRAY_COMMON_INCLUDES})
target_link_libraries(test_xir_root_effects PRIVATE xray_xir_source)
target_compile_definitions(test_xir_root_effects PRIVATE
    XR_ROOT_EFFECT_FIXTURES="${PROJECT_SOURCE_DIR}/tests/fixtures/xir_root_effects"
    XR_ROOT_EFFECT_STDLIB="${PROJECT_SOURCE_DIR}/stdlib")
if(MSVC)
    target_compile_options(test_xir_root_effects PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_xir_root_effects PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME test_xir_control_summary_owner COMMAND test_xir_root_effects --control-summary)
add_test(NAME test_xir_source_storage_owner COMMAND test_xir_root_effects --source-storage)
add_test(NAME test_xir_entry_footprint_owner COMMAND test_xir_root_effects --entry-footprint)
add_test(NAME test_xir_root_lifetimes COMMAND test_xir_root_effects --lifetimes)
set_tests_properties(test_xir_root_lifetimes PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE PROCESSORS 1
    LABELS "unit;xir;metadata;ownership;compiler-fault")
add_test(NAME test_xir_module_effect_export COMMAND test_xir_root_effects --module-export)
add_test(NAME test_xir_indirect_callable_binding COMMAND test_xir_root_effects --indirect-bindings)
set_tests_properties(test_xir_indirect_callable_binding PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE PROCESSORS 1
    LABELS "unit;xir;metadata;ownership;compiler-fault")
set_tests_properties(test_xir_module_effect_export PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE PROCESSORS 1
    LABELS "unit;xir;metadata;ownership;compiler-fault")
set_tests_properties(test_xir_control_summary_owner test_xir_source_storage_owner test_xir_entry_footprint_owner PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE PROCESSORS 1
    LABELS "unit;xir;metadata;ownership;compiler-fault")

add_executable(test_xir_nosuspend_cold ${CMAKE_CURRENT_LIST_DIR}/test_xir_nosuspend_cold.c)
target_include_directories(test_xir_nosuspend_cold PRIVATE ${XRAY_COMMON_INCLUDES})
target_link_libraries(test_xir_nosuspend_cold PRIVATE xray_xir_source)
target_compile_definitions(test_xir_nosuspend_cold PRIVATE XR_NOSUSPEND_COLD_STDLIB="${PROJECT_SOURCE_DIR}/stdlib")
if(MSVC)
    target_compile_options(test_xir_nosuspend_cold PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(test_xir_nosuspend_cold PRIVATE -Wall -Wextra -Werror)
endif()
set(nosuspend_cold_root "${CMAKE_CURRENT_BINARY_DIR}/nosuspend_cold")
file(MAKE_DIRECTORY "${nosuspend_cold_root}/time")
add_test(NAME test_xir_nosuspend_cold COMMAND test_xir_nosuspend_cold "${nosuspend_cold_root}")
set_tests_properties(test_xir_nosuspend_cold PROPERTIES TIMEOUT 30 LABELS "unit;xir;checked;source;ownership")
