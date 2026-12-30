cmake_minimum_required(VERSION 4.2...4.5)

foreach(required IN ITEMS
        ENGINE_BINARY_DIR CONSUMER_SOURCE_DIR TEST_ROOT CONFIGURATION
        ENGINE_GENERATOR ENGINE_VERSION)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${TEST_ROOT}")
set(prefix "${TEST_ROOT}/prefix")
set(consumer_binary "${TEST_ROOT}/build")

execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${ENGINE_BINARY_DIR}"
        --config "${CONFIGURATION}"
        --prefix "${prefix}"
        --component Engine
    RESULT_VARIABLE install_result
    OUTPUT_VARIABLE install_output
    ERROR_VARIABLE install_error)
if(NOT install_result EQUAL 0)
    message(FATAL_ERROR
        "Engine install failed:\n${install_output}${install_error}")
endif()

set(configure_command
    "${CMAKE_COMMAND}"
    -S "${CONSUMER_SOURCE_DIR}"
    -G "${ENGINE_GENERATOR}"
    "-DCMAKE_PREFIX_PATH=${prefix}"
    "-DLAIUE_EXPECTED_VERSION=${ENGINE_VERSION}")
if(ENGINE_SANITIZERS AND NOT HOST_WIN32)
    # Рантайм санитайзеров у GCC и Clang разный, а Clang не вносит его в
    # разделяемые библиотеки: потребитель собирается тем же компилятором.
    if(DEFINED ENGINE_C_COMPILER AND NOT "${ENGINE_C_COMPILER}" STREQUAL "")
        list(APPEND configure_command "-DCMAKE_C_COMPILER=${ENGINE_C_COMPILER}")
    endif()
    list(APPEND configure_command
        "-DCMAKE_C_FLAGS=-fno-omit-frame-pointer -fsanitize=address,undefined"
        "-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined")
endif()
if(DEFINED ENGINE_GENERATOR_PLATFORM
   AND NOT "${ENGINE_GENERATOR_PLATFORM}" STREQUAL "")
    list(APPEND configure_command -A "${ENGINE_GENERATOR_PLATFORM}")
endif()
if(DEFINED ENGINE_GENERATOR_TOOLSET
   AND NOT "${ENGINE_GENERATOR_TOOLSET}" STREQUAL "")
    list(APPEND configure_command -T "${ENGINE_GENERATOR_TOOLSET}")
endif()
execute_process(
    COMMAND ${configure_command} -B "${consumer_binary}"
    RESULT_VARIABLE configure_result
    OUTPUT_VARIABLE configure_output
    ERROR_VARIABLE configure_error)
if(NOT configure_result EQUAL 0)
    message(FATAL_ERROR
        "Consumer configure failed:\n${configure_output}${configure_error}")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${consumer_binary}"
        --config "${CONFIGURATION}"
    RESULT_VARIABLE build_result
    OUTPUT_VARIABLE build_output
    ERROR_VARIABLE build_error)
if(NOT build_result EQUAL 0)
    message(FATAL_ERROR
        "Consumer build failed:\n${build_output}${build_error}")
endif()

execute_process(
    COMMAND "${CMAKE_CTEST_COMMAND}" --test-dir "${consumer_binary}" -C "${CONFIGURATION}"
        --no-tests=error --output-on-failure --timeout 15
    COMMAND_ERROR_IS_FATAL ANY)

if(ENGINE_MULTI_CONFIG)
    set(executable_directory
        "${consumer_binary}/${CONFIGURATION}")
else()
    set(executable_directory "${consumer_binary}")
endif()
if(GUARDIAN_TEST)
    file(COPY_FILE "${GUARDIAN_TEST}" "${executable_directory}/guardian test.exe")
    execute_process(COMMAND "${executable_directory}/guardian test.exe"
        WORKING_DIRECTORY "${TEST_ROOT}" TIMEOUT 40 COMMAND_ERROR_IS_FATAL ANY)
endif()
execute_process(
    COMMAND ${configure_command} -B "${consumer_binary}-mixed" -DLAIUE_TEST_MIXED=ON
    RESULT_VARIABLE mixed_result
    OUTPUT_VARIABLE mixed_out ERROR_VARIABLE mixed_err)
if(mixed_result EQUAL 0 OR NOT "${mixed_err}" MATCHES "LAIUE_PROCESS_MODE")
    message(FATAL_ERROR "Mixed profile not rejected as expected:\n${mixed_out}${mixed_err}")
endif()

# Verify staging before the directly linked consumer receives the entire SDK.
# A rebuild must restore a missing provider even if the executable is current.
file(GLOB staged_numeric "${executable_directory}/*laiue_numeric.*")
if(NOT staged_numeric)
    message(FATAL_ERROR "The bootstrap consumer did not stage numeric")
endif()
file(MAKE_DIRECTORY "${executable_directory}/providers")
foreach(provider IN LISTS staged_numeric)
    get_filename_component(name "${provider}" NAME)
    file(RENAME "${provider}" "${executable_directory}/providers/${name}")
endforeach()
if(HOST_WIN32)
    set(executable_suffix ".exe")
else()
    set(executable_suffix "")
endif()
file(GLOB leaked "${consumer_binary}/ISOLATED/*laiue_numeric.*"
                 "${consumer_binary}/ISOLATED/*laiue_fault.*")
if(leaked)
    message(FATAL_ERROR "Isolated client received local providers: ${leaked}")
endif()
foreach(mode IN ITEMS DIRECT ISOLATED)
    execute_process(
        COMMAND "${consumer_binary}/${mode}/profile_${mode}${executable_suffix}"
        WORKING_DIRECTORY "${TEST_ROOT}"
        COMMAND_ERROR_IS_FATAL ANY)
endforeach()

if(EXISTS "${prefix}/include/laiue/ui/ui_service.h")
    execute_process(
        COMMAND "${consumer_binary}/ui-only/laiue_ui_consumer${executable_suffix}"
        WORKING_DIRECTORY "${consumer_binary}/ui-only"
        COMMAND_ERROR_IS_FATAL ANY)
endif()
execute_process(
    COMMAND "${executable_directory}/laiue_bootstrap_consumer${executable_suffix}" isolated
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${consumer_binary}"
        --config "${CONFIGURATION}" --target laiue_bootstrap_consumer
    COMMAND_ERROR_IS_FATAL ANY)
foreach(provider IN LISTS staged_numeric)
    if(NOT EXISTS "${provider}")
        message(FATAL_ERROR "Rebuilding did not restore ${provider}")
    endif()
endforeach()
if(HOST_WIN32)
    file(COPY "${prefix}/bin/" DESTINATION "${executable_directory}")
endif()
file(MAKE_DIRECTORY "${TEST_ROOT}/work")
foreach(consumer IN ITEMS laiue_consumer laiue_bootstrap_consumer laiue_worker_consumer
                          laiue_live_consumer)
    execute_process(
        COMMAND "${executable_directory}/${consumer}${executable_suffix}"
        WORKING_DIRECTORY "${TEST_ROOT}/work"
        RESULT_VARIABLE run_result
        OUTPUT_VARIABLE run_output
        ERROR_VARIABLE run_error)
    if(NOT run_result EQUAL 0)
        message(FATAL_ERROR
            "Installed ${consumer} failed (${run_result}):\n"
            "${run_output}${run_error}")
    endif()
    if(consumer STREQUAL "laiue_bootstrap_consumer")
        string(REGEX MATCH "kv_queue_timing_ms [^\r\n]+" kv_timing "${run_output}")
        if(kv_timing)
            message(STATUS "${kv_timing}")
        endif()
    endif()
endforeach()
