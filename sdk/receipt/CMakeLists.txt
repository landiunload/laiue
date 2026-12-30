cmake_minimum_required(VERSION 4.2)
project(receipt LANGUAGES C)
find_package(laiue 0.3.0 CONFIG REQUIRED)

add_executable(receipt main.c)
target_compile_features(receipt PRIVATE c_std_17)
laiue_use_modules(receipt numeric)

enable_testing()
add_test(NAME receipt.total COMMAND receipt 12 0.10 0.2)
set_tests_properties(receipt.total PROPERTIES PASS_REGULAR_EXPRESSION "^Total 12[.]30[\r\n]*$")
add_test(NAME receipt.limit COMMAND receipt 92233720368547758.06 0.01)
set_tests_properties(receipt.limit PROPERTIES
    PASS_REGULAR_EXPRESSION "^Total 92233720368547758[.]07[\r\n]*$")

add_test(NAME receipt.invalid COMMAND "${CMAKE_COMMAND}"
    "-DAPP=$<TARGET_FILE:receipt>" -P "${CMAKE_CURRENT_SOURCE_DIR}/reject.cmake")
