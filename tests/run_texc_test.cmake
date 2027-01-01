# Exercise the real CLI and preserve a previous successful conversion on failure.
file(MAKE_DIRECTORY "${WORK_DIRECTORY}")
set(output "${WORK_DIRECTORY}/color.lt")
set(input "${FIXTURES}/palette.png")
file(REMOVE "${output}")

function(convert expected)
    execute_process(COMMAND "${TEXC}" ${ARGN} "${output}"
        RESULT_VARIABLE code OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
    if(NOT "${code}" STREQUAL "${expected}")
        message(FATAL_ERROR "texc ${ARGN} returned ${code}, expected ${expected}. ${stdout}${stderr}")
    endif()
    if(DEFINED reference)
        file(SHA256 "${output}" current)
        if(NOT current STREQUAL reference)
            message(FATAL_ERROR "texc modified the previous output after a failed conversion")
        endif()
    endif()
endfunction()

convert(0 --size 0003 --normal "${input}" "${input}")
file(READ "${output}" header LIMIT 18 HEX)
file(SIZE "${output}" bytes)
# LT v2, 3 x 3, one frame, albedo and normal, one duration.
if(NOT header STREQUAL "4c5453310200280003000300010000000200" OR NOT bytes EQUAL 114)
    message(FATAL_ERROR "Unexpected texture header or size (${header}, ${bytes})")
endif()
file(SHA256 "${output}" reference)

# Use a missing file to distinguish argument rejection from a decode error.
set(missing "${WORK_DIRECTORY}/missing.png")
convert(1 --size 4096 "${missing}")
foreach(size 0 4097 4294967297 999999999999999999999 12x)
    convert(2 --size "${size}" "${missing}")
endforeach()
convert(1 --normal "${FIXTURES}/anim.gif" "${input}")
