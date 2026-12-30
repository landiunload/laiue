cmake_minimum_required(VERSION 4.2)
project(checkpoint LANGUAGES C)
find_package(laiue 0.3.0 CONFIG REQUIRED)

add_executable(checkpoint main.c)
target_compile_features(checkpoint PRIVATE c_std_17)
laiue_use_modules(checkpoint journal kv)

enable_testing()
add_test(NAME store.checkpoint COMMAND "${CMAKE_COMMAND}"
    "-DAPP=$<TARGET_FILE:checkpoint>" -P "${CMAKE_CURRENT_SOURCE_DIR}/check.cmake")
