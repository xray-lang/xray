# The type pool and the memory of one compilation. Both the program tree and XIR
# stand on this module, so it links neither of them.
add_library(xray_types STATIC xcompile_context.c xty_pool.c xty_inline_bytes.c xty_move_only.c xty_container.c xty_view.c xty_constraints.c xty_interface.c
    xty_interface_members.c xty_declarations.c)
# One table of what the library declares as native, shared by every layer that names a declaration.
add_library(xray_native_registry STATIC ../shared/xnative_registry.c)
add_dependencies(xray_native_registry gen-native-type-defs)
target_include_directories(xray_native_registry PUBLIC ${PROJECT_SOURCE_DIR}/src)
add_dependencies(xray_types gen-native-type-defs)
target_include_directories(xray_types PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(xray_types PUBLIC xray_compile_resources xray_native_registry)
target_compile_features(xray_types PUBLIC c_std_11)
set_target_properties(xray_types PROPERTIES C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(xray_types PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(xray_types PRIVATE -Wall -Wextra -Werror -pedantic)
endif()
