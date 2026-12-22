add_test(NAME readme_examples COMMAND ${XRAY_PYTHON} -X utf8 "${CMAKE_CURRENT_LIST_DIR}/test_readme_examples.py"
    --root "${PROJECT_SOURCE_DIR}" --binary $<TARGET_FILE:xray>)
set_tests_properties(readme_examples PROPERTIES TIMEOUT 240 LABELS "unit;xir;source;docs;ownership")
