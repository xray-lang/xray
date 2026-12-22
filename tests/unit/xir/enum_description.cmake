

add_test(NAME test_xir_nominal_authority COMMAND test_xir_checked --nominal-authority)
set_tests_properties(test_xir_nominal_authority PROPERTIES TIMEOUT 30
    LABELS "unit;xir;metadata;ownership;authority")
