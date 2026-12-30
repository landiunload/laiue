# A missing module also produces a nonzero exit code. Check for input errors specifically.
function(expect_rejected)
    execute_process(COMMAND "${APP}" ${ARGN}
        RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE message)
    if(NOT status STREQUAL "2" OR NOT output STREQUAL "" OR message STREQUAL "")
        message(FATAL_ERROR "Unexpected result for [${ARGN}] (${status}) ${output} ${message}")
    endif()
endfunction()

expect_rejected()
expect_rejected(1 -0.01)
expect_rejected(1.001)
expect_rejected(12 xyz)
expect_rejected(92233720368547758.07 0.01)
