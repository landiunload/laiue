cmake_minimum_required(VERSION 4.2...4.5)
project(laiue_consumer LANGUAGES C)

# The installed-consumer test passes the engine's own version; a standalone
# configure accepts any compatible SDK.
find_package(laiue ${LAIUE_EXPECTED_VERSION} CONFIG REQUIRED)

# The controller must reject even indirect links to in-process providers.
if(LAIUE_TEST_MIXED)
    add_library(bridge INTERFACE)
    target_link_libraries(bridge INTERFACE laiue::numeric)
    add_executable(mixed profile_consumer.c)
    laiue_service_profile(mixed ISOLATED)
    target_link_libraries(mixed PRIVATE bridge)
    return()
endif()

# Build the starter projects from the installed package, each in its own directory.
if(DEFINED LAIUE_EXPECTED_VERSION)
    enable_testing()
    if(TARGET laiue::navigation)
        add_subdirectory("${laiue_SDK_DIR}/route" "starters/route")
    elseif(EXISTS "${laiue_SDK_DIR}/route")
        message(FATAL_ERROR "Route starter installed without laiue::navigation")
    endif()
    add_subdirectory("${laiue_SDK_DIR}/receipt" "starters/receipt")
    if(TARGET laiue::journal AND TARGET laiue::kv)
        add_subdirectory("${laiue_SDK_DIR}/store" "starters/store")
    endif()
endif()

add_executable(laiue_consumer consumer.c)
if(TARGET laiue::guardian)
    add_custom_command(TARGET laiue_consumer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:laiue::guardian>"
            "$<TARGET_FILE_DIR:laiue_consumer>"
        VERBATIM)
endif()
target_compile_features(laiue_consumer PRIVATE c_std_17)
target_link_libraries(laiue_consumer PRIVATE laiue::engine)
if(TARGET laiue::render)
    target_compile_definitions(laiue_consumer PRIVATE
        LAIUE_CONSUMER_HAS_GRAPHICS=1)
endif()

# The recommended application shape: only the static bootstrap is linked and
# every technology is loaded by name at run time.
add_executable(laiue_bootstrap_consumer bootstrap_consumer.c)
target_compile_features(laiue_bootstrap_consumer PRIVATE c_std_17)
set(services numeric)
foreach(service IN ITEMS channel snapshot deadline latency csv json file_reader)
    if(TARGET laiue::${service})
        string(TOUPPER "${service}" name)
        target_compile_definitions(laiue_bootstrap_consumer PRIVATE LAIUE_CONSUMER_HAS_${name}=1)
        list(APPEND services ${service})
    endif()
endforeach()
if(TARGET laiue::journal AND TARGET laiue::http)
    target_compile_definitions(laiue_bootstrap_consumer PRIVATE LAIUE_CONSUMER_HAS_SERVICES=1)
    list(APPEND services journal http)
    if(TARGET laiue::kv)
        target_compile_definitions(laiue_bootstrap_consumer PRIVATE LAIUE_CONSUMER_HAS_KV=1)
        list(APPEND services kv task)
    endif()
endif()
laiue_use_modules(laiue_bootstrap_consumer ${services})

if(TARGET laiue::ui)
    add_executable(laiue_ui_consumer ui_consumer.c)
    target_compile_features(laiue_ui_consumer PRIVATE c_std_17)
    set_target_properties(laiue_ui_consumer PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/ui-only>")
    laiue_use_modules(laiue_ui_consumer ui)
endif()

add_executable(laiue_worker_consumer worker_consumer.c)
target_compile_features(laiue_worker_consumer PRIVATE c_std_17)
target_link_libraries(laiue_worker_consumer PRIVATE laiue::bootstrap)
# Reuse the staged numeric provider in the same directory.
add_dependencies(laiue_worker_consumer laiue_bootstrap_consumer)

get_target_property(laiue_include_root laiue::bootstrap INTERFACE_INCLUDE_DIRECTORIES)
if(DEFINED LAIUE_EXPECTED_VERSION OR EXISTS "${laiue_include_root}/mod/live_module.h")
    set(live_sample "${laiue_SDK_DIR}/live_module")
    add_executable(laiue_live_consumer live_consumer.c)
    target_compile_features(laiue_live_consumer PRIVATE c_std_17)
    target_link_libraries(laiue_live_consumer PRIVATE laiue::bootstrap)
    target_include_directories(laiue_live_consumer PRIVATE "${live_sample}")
    function(add_live_build name generation step abi reject)
        add_library(laiue_live_${name} SHARED "${live_sample}/logic.c")
        target_compile_features(laiue_live_${name} PRIVATE c_std_17)
        target_include_directories(laiue_live_${name} PRIVATE "${laiue_include_root}")
        target_compile_definitions(laiue_live_${name} PRIVATE
            LAIUE_DEMO_GENERATION=${generation} LAIUE_DEMO_STEP=${step}
            LAIUE_DEMO_ABI=${abi} LAIUE_DEMO_REJECT=${reject})
        add_dependencies(laiue_live_consumer laiue_live_${name})
    endfunction()
    add_live_build(a 1 1 1 0)
    add_live_build(b 2 3 1 0)
    add_live_build(abi 3 1 2 0)
    add_live_build(reject 4 1 1 1)
endif()
if(DEFINED LAIUE_EXPECTED_VERSION OR EXISTS "${laiue_include_root}/config/config.h")
    target_compile_definitions(laiue_bootstrap_consumer PRIVATE LAIUE_CONSUMER_HAS_CONFIG=1)
endif()
if(DEFINED LAIUE_EXPECTED_VERSION OR EXISTS "${laiue_include_root}/arena/arena.h")
    target_compile_definitions(laiue_bootstrap_consumer PRIVATE LAIUE_CONSUMER_HAS_ARENA=1)
endif()
add_library(laiue_fault SHARED fault_provider.c)
target_compile_features(laiue_fault PRIVATE c_std_17)
target_include_directories(laiue_fault PRIVATE "${laiue_include_root}")
foreach(version IN ITEMS 1 2)
    set(worker "laiue_fault_worker${version}")
    add_executable(${worker} fault_worker.c)
    target_compile_features(${worker} PRIVATE c_std_17)
    target_compile_definitions(${worker} PRIVATE FAULT_ABI=${version})
    target_link_libraries(${worker} PRIVATE laiue::bootstrap)
    add_dependencies(${worker} laiue_fault)
    add_dependencies(laiue_worker_consumer ${worker})
endforeach()

# Compile the same application and adapters with both SDK profiles.
add_library(laiue::fault ALIAS laiue_fault)
foreach(mode IN ITEMS DIRECT ISOLATED)
    set(app "profile_${mode}")
    add_executable(${app} profile_consumer.c)
    target_compile_features(${app} PRIVATE c_std_17)
    set_target_properties(${app} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/${mode}>")
    laiue_service_profile(${app} ${mode})
    laiue_add_service(${app} amounts numeric numeric_adapter.c)
    laiue_add_service(${app} counter fault counter_adapter.c)
endforeach()

# Every installed header must compile on its own with the SDK include root, as
# an application includes it. One generated source per header keeps a missing
# include from hiding behind an earlier one.
file(GLOB_RECURSE laiue_public_headers RELATIVE "${laiue_include_root}"
    "${laiue_include_root}/*.h")
if(NOT laiue_public_headers)
    message(FATAL_ERROR "No public headers under ${laiue_include_root}")
endif()
set(laiue_header_sources)
foreach(header IN LISTS laiue_public_headers)
    string(MAKE_C_IDENTIFIER "${header}" header_identifier)
    set(header_source "${CMAKE_CURRENT_BINARY_DIR}/headers/${header_identifier}.c")
    file(CONFIGURE OUTPUT "${header_source}"
        CONTENT "#include \"${header}\"\n\nint laiue_header_${header_identifier};\n"
        @ONLY NEWLINE_STYLE LF)
    list(APPEND laiue_header_sources "${header_source}")
endforeach()
add_library(laiue_public_headers OBJECT ${laiue_header_sources})
target_compile_features(laiue_public_headers PRIVATE c_std_17)
target_link_libraries(laiue_public_headers PRIVATE laiue::bootstrap)
add_dependencies(laiue_consumer laiue_public_headers)
