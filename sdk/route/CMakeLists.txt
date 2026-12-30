cmake_minimum_required(VERSION 4.2)
project(find_route LANGUAGES C)
find_package(laiue 0.3.0 CONFIG REQUIRED)

add_executable(find_route main.c)
target_compile_features(find_route PRIVATE c_std_17)
laiue_use_modules(find_route navigation)

enable_testing()
add_test(NAME route.map COMMAND find_route)
set_tests_properties(route.map PROPERTIES PASS_REGULAR_EXPRESSION "35 cells  ->  10 waypoints")
add_test(NAME route.shortest COMMAND find_route --shortest)
set_tests_properties(route.shortest PROPERTIES SKIP_RETURN_CODE 125
    PASS_REGULAR_EXPRESSION "Shortest  38[.]30 cells  ->  11 waypoints")

add_test(NAME route.corners COMMAND find_route --corners)
set_tests_properties(route.corners PROPERTIES SKIP_RETURN_CODE 125
    PASS_REGULAR_EXPRESSION "Corners  38[.]08 cells  ->  10 waypoints")
