cmake_minimum_required(VERSION 4.2)
string(RANDOM LENGTH 24 ALPHABET 0123456789abcdef suffix)
set(path "checkpoint-${suffix}.kv")
if(EXISTS "${path}" OR IS_SYMLINK "${path}")
    message(FATAL_ERROR "Test path already in use")
endif()
execute_process(COMMAND "${APP}" "${path}"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error)
# Only the successful creator and its post-create error path own the file.
if(status STREQUAL "3")
    file(REMOVE "${path}")
endif()
if(NOT status STREQUAL "0")
    message(FATAL_ERROR "Checkpoint failed (${status}) ${error}")
endif()

file(READ "${path}" before HEX)
execute_process(COMMAND "${APP}" "${path}"
    RESULT_VARIABLE retry OUTPUT_VARIABLE extra ERROR_VARIABLE refusal)
file(READ "${path}" after HEX)
file(REMOVE "${path}")
if(NOT output MATCHES "Stale update rejected[.][\r\n]+Restored checkpoint 1 in Atrium with score 2400[.]" OR
   NOT retry STREQUAL "2" OR NOT extra STREQUAL "" OR NOT refusal MATCHES "File already exists" OR
   NOT before STREQUAL after OR EXISTS "${path}")
    message(FATAL_ERROR "Unexpected checkpoint result (${retry}) ${output} ${extra} ${refusal}")
endif()
