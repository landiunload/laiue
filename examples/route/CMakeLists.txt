if(LAIUE_BUILD_SEPARATE_GRAPHICS_PROVIDERS)
    set(route_graphics graphics_d3d12 graphics_vulkan)
else()
    set(route_graphics render)
endif()
laiue_add_program(laiue_route main.c
    MODULES window input navigation ui ${route_graphics}
    WINDOWED
    ANDROID_PACKAGE dev.laiue.route
    ANDROID_LABEL "laiue Route"
    ANDROID_ORIENTATION sensorLandscape)
if(NOT LAIUE_BUILD_SEPARATE_GRAPHICS_PROVIDERS)
    target_compile_definitions(laiue_route PRIVATE LAIUE_USE_RENDER_MODULE=1)
endif()
target_link_libraries(laiue_route PRIVATE laiue_math_support)
