cmake_minimum_required(VERSION 4.2...4.5)
project(laiue_live_module LANGUAGES C)
find_package(laiue CONFIG REQUIRED)

add_executable(live_app demo.c)
target_compile_features(live_app PRIVATE c_std_17)
laiue_use_modules(live_app task)
set_target_properties(live_app PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/run>")

# The application keeps running from run/ while the linker writes to stage/.
if(NOT DEFINED DEMO_SOURCE)
    set(DEMO_SOURCE logic.c)
endif()
add_library(laiue_edit SHARED "${DEMO_SOURCE}")
target_compile_features(laiue_edit PRIVATE c_std_17)
target_include_directories(laiue_edit PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "$<TARGET_PROPERTY:laiue::bootstrap,INTERFACE_INCLUDE_DIRECTORIES>")
target_compile_definitions(laiue_edit PRIVATE LAIUE_DEMO_ABI=1 LAIUE_DEMO_REJECT=0)
set_target_properties(laiue_edit PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/stage>"
    LIBRARY_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/stage>")
