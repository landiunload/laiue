if(LAIUE_BUILD_SEPARATE_GRAPHICS_PROVIDERS)
    set(viewer_graphics graphics_d3d12 graphics_vulkan)
else()
    set(viewer_graphics render)
endif()
laiue_add_program(laiue_viewer viewer.c
    MODULES window input ui ${viewer_graphics}
    WINDOWED
    ANDROID_PACKAGE dev.laiue.viewer
    ANDROID_LABEL "laiue viewer")
if(NOT LAIUE_BUILD_SEPARATE_GRAPHICS_PROVIDERS)
    target_compile_definitions(laiue_viewer PRIVATE LAIUE_USE_RENDER_MODULE=1)
endif()
target_link_libraries(laiue_viewer PRIVATE laiue::media_support)
