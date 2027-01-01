# Manual benchmarks: built on request, never part of ALL or CTest. Each one
# prints its timings and a checksum that must not change between builds.
set(laiue_src "${PROJECT_SOURCE_DIR}/src")

laiue_add_harness(laiue_arena_benchmark ArenaBenchmarkEntryPoint arena_benchmark.c
    LIBRARIES laiue::platform_support)
laiue_add_harness(laiue_config_benchmark ConfigBenchmarkEntryPoint config_benchmark.c
    BOOTSTRAP)
laiue_add_harness(laiue_application_benchmark ApplicationBenchmarkEntryPoint
    application_benchmark.c LIBRARIES laiue_numeric laiue::platform_support)
laiue_add_harness(laiue_uint128_benchmark UInt128BenchmarkEntryPoint
    uint128_benchmark.c LIBRARIES laiue_numeric)

if(TARGET laiue_guardian AND LAIUE_PLATFORM_WINDOWS AND TARGET laiue_ui)
    laiue_add_harness(laiue_guardian_benchmark GuardianBenchmarkEntryPoint
        guardian_benchmark.c LIBRARIES laiue::ui user32 shell32 psapi DEPENDS laiue_guardian)
endif()

if(TARGET laiue_csv)
    laiue_add_harness(laiue_csv_benchmark CsvBenchmarkEntryPoint csv_benchmark.c
        LIBRARIES laiue::csv)
    laiue_add_harness(laiue_csv_write_benchmark CsvWriteBenchmarkEntryPoint csv_write_benchmark.c
        LIBRARIES laiue::csv laiue::platform_support)
endif()

if(TARGET laiue_json)
    laiue_add_harness(laiue_json_benchmark JsonBenchmarkEntryPoint json_benchmark.c
        LIBRARIES laiue::json laiue::platform_support)
    laiue_add_harness(laiue_json_read_benchmark JsonReadBenchmarkEntryPoint json_read_benchmark.c
        LIBRARIES laiue::json laiue::platform_support)
endif()

if(TARGET laiue_deadline)
    laiue_add_harness(laiue_deadline_benchmark DeadlineBenchmarkEntryPoint
        deadline_benchmark.c LIBRARIES laiue::deadline laiue::platform_support)
endif()

if(TARGET laiue_channel AND TARGET laiue_snapshot)
    laiue_add_harness(laiue_handoff_benchmark HandoffBenchmarkEntryPoint
        handoff_benchmark.c LIBRARIES laiue::channel laiue::snapshot laiue::platform_support)
endif()

if(TARGET laiue_latency)
    laiue_add_harness(laiue_latency_benchmark LatencyBenchmarkEntryPoint
        latency_benchmark.c LIBRARIES laiue::latency laiue::platform_support)
endif()

if(TARGET laiue_kv)
    laiue_add_harness(laiue_kv_benchmark KvBenchmarkEntry kv_benchmark.c
        LIBRARIES laiue::kv laiue::journal laiue::platform_support)
    laiue_add_harness(laiue_queued_kv_benchmark QueuedKvBenchmarkEntry queued_kv_benchmark.c
        LIBRARIES laiue::kv laiue::journal laiue::task laiue::platform_support)
endif()

if(TARGET laiue_journal)
    laiue_add_harness(laiue_journal_benchmark JournalBenchmarkEntryPoint journal_benchmark.c
        LIBRARIES laiue::journal laiue::platform_support)
endif()

# Simulation.
laiue_add_harness(laiue_world_benchmark WorldReadBenchmarkEntryPoint world_read_benchmark.c
    LIBRARIES laiue_world laiue_numeric)
laiue_add_harness(laiue_world_batch_benchmark WorldBatchBenchmarkEntryPoint world_batch_benchmark.c
    LIBRARIES laiue_world laiue_numeric)
laiue_add_harness(laiue_physics_benchmark PhysicsBenchmarkEntryPoint physics_benchmark.c
    LIBRARIES laiue_physics laiue_numeric)
laiue_add_harness(laiue_numeric_physics_benchmark NumericPhysicsBenchmarkEntryPoint
    numeric_physics_benchmark.c LIBRARIES laiue_numeric)
laiue_add_harness(laiue_voxel_body_benchmark VoxelBodyBenchmarkEntryPoint voxel_body_benchmark.c
    LIBRARIES laiue_physics)
laiue_add_harness(laiue_rigid_solver_profile RigidSolverProfileEntryPoint rigid_solver_profile.c
    LIBRARIES laiue_physics laiue_numeric)
laiue_add_harness(laiue_task_completion_benchmark TaskCompletionBenchmarkEntry task_completion_benchmark.c
    LIBRARIES laiue::task laiue::platform_support)
laiue_add_harness(laiue_task_queue_benchmark TaskQueueBenchmarkEntry task_queue_benchmark.c
    LIBRARIES laiue::task laiue::platform_support)
laiue_add_harness(laiue_task_queue_start_benchmark TaskQueueStartBenchmarkEntry
    task_queue_start_benchmark.c LIBRARIES laiue::task laiue::platform_support)
laiue_add_harness(laiue_task_pool_benchmark TaskPoolBenchmarkEntryPoint task_pool_benchmark.c
    LIBRARIES laiue::task)
laiue_add_harness(laiue_task_pool_start_benchmark TaskPoolStartBenchmarkEntry
    task_pool_start_benchmark.c LIBRARIES laiue::task laiue::platform_support)
if(TARGET laiue_navigation)
    laiue_add_harness(laiue_navigation_benchmark NavigationBenchmarkEntryPoint navigation_benchmark.c
        LIBRARIES laiue::navigation laiue::task laiue::platform_support)
    laiue_add_harness(laiue_navigation_sight_benchmark NavigationSightEntry navigation_sight_benchmark.c
        LIBRARIES laiue::navigation laiue::platform_support)
    laiue_add_harness(laiue_navigation_clearance_benchmark NavigationClearanceEntry navigation_clearance_benchmark.c
        LIBRARIES laiue::navigation laiue::platform_support)
endif()
laiue_add_harness(laiue_persist_benchmark PersistBenchmarkEntryPoint persist_benchmark.c
    LIBRARIES laiue::persist laiue::task laiue::platform_support)
laiue_add_harness(laiue_persist_writer_benchmark PersistWriterBenchmarkEntryPoint
    persist_writer_benchmark.c LIBRARIES laiue::persist laiue::platform_support)
laiue_add_harness(laiue_net_benchmark NetBenchmarkEntryPoint net_benchmark.c
    LIBRARIES laiue::net laiue::platform_support)
laiue_add_harness(laiue_net_unreliable_queue_benchmark NetUnreliableQueueBenchmarkEntryPoint
    net_unreliable_queue_benchmark.c "${laiue_src}/net/net_channel.c"
    "${laiue_src}/net/net_wire.c" STATIC LIBRARIES laiue::platform_support)
# Private physics helpers are compiled into the benchmark instead of exported.
laiue_add_harness(laiue_broadphase_benchmark BroadphaseBenchmarkEntryPoint broadphase_benchmark.c
    "${laiue_src}/simulation/physics/rigid_broadphase.c" STATIC INCLUDES "${laiue_src}")
laiue_add_harness(laiue_compound_benchmark CompoundBenchmarkEntryPoint compound_benchmark.c
    "${laiue_src}/simulation/physics/compound_bvh.c" PRECISE_FP LIBRARIES laiue::physics)
if(TARGET laiue_walk_common)
    laiue_add_harness(laiue_walk_simulation_benchmark WalkSimulationBenchmarkEntryPoint
        walk_simulation_benchmark.c LIBRARIES laiue_walk_common laiue_physics laiue_numeric
        laiue::math_support laiue::platform_support INCLUDES "${PROJECT_SOURCE_DIR}/examples/walk")
    laiue_add_harness(laiue_ragdoll_benchmark RagdollBenchmarkEntryPoint ragdoll_benchmark.c
        LIBRARIES laiue_walk_common laiue_physics laiue_numeric laiue::math_support)
endif()
if(TARGET laiue_mesh_world)
    laiue_add_harness(laiue_mesh_world_query_benchmark MeshWorldQueryBenchmarkEntryPoint
        mesh_world_query_benchmark.c STATIC LIBRARIES laiue_mesh_world
        INCLUDES "${laiue_src}/simulation" "${laiue_src}/modding")
endif()

# Content, modules and mods.
laiue_add_harness(laiue_content_catalog_benchmark ContentCatalogBenchmarkEntryPoint
    content_catalog_benchmark.c LIBRARIES laiue_content)
laiue_add_harness(laiue_content_loader_benchmark ContentLoaderBenchmarkEntryPoint
    content_loader_benchmark.c LIBRARIES laiue_content)
if(TARGET laiue_mod)
    laiue_add_harness(laiue_mod_benchmark ModBenchmarkEntryPoint mod_benchmark.c
        LIBRARIES laiue_mod)
endif()
if(TARGET laiue_bootstrap)
    laiue_add_harness(laiue_module_host_benchmark ModuleHostBenchmarkEntryPoint
        module_host_benchmark.c BOOTSTRAP)
endif()
if(TARGET laiue_animation)
    laiue_add_harness(laiue_animation_benchmark AnimationBenchmarkEntryPoint animation_benchmark.c
        PRECISE_FP LIBRARIES laiue_animation)
    laiue_add_harness(laiue_animation_load_benchmark AnimationLoadBenchmarkEntryPoint
        animation_load_benchmark.c PRECISE_FP LIBRARIES laiue_animation laiue::media_support)
endif()
if(TARGET laiue_media_support)
    laiue_add_harness(laiue_image_benchmark ImageBenchmarkEntryPoint image_benchmark.c
        LIBRARIES laiue::media_support)
    laiue_add_harness(laiue_image_resample_benchmark ImageResampleBenchmarkEntryPoint
        image_resample_benchmark.c LIBRARIES laiue::media_support)
    laiue_add_harness(laiue_png_decode_benchmark PngDecodeBenchmarkEntryPoint
        png_decode_benchmark.c INCLUDES "${laiue_src}" LIBRARIES laiue::media_support)
endif()

# File I/O.
laiue_add_harness(laiue_read_window_benchmark ReadWindowBenchmarkEntryPoint
    read_window_benchmark.c LIBRARIES laiue::platform_support)
laiue_add_harness(laiue_write_buffer_benchmark WriteBufferBenchmarkEntryPoint
    write_buffer_benchmark.c LIBRARIES laiue::platform_support)

# Audio.
if(TARGET laiue_audio)
    laiue_add_harness(laiue_audio_open_benchmark AudioOpenBenchmarkEntryPoint
        audio_open_benchmark.c LIBRARIES laiue_audio)
    laiue_add_harness(laiue_audio_mixer_benchmark AudioMixerBenchmarkEntryPoint
        audio_mixer_benchmark.c LIBRARIES laiue_audio)
    laiue_add_harness(laiue_audio_stream_benchmark AudioStreamBenchmarkEntryPoint
        audio_stream_benchmark.c LIBRARIES laiue_audio)
    laiue_add_harness(laiue_wave_stream_benchmark WaveStreamBenchmarkEntryPoint
        wave_stream_benchmark.c LIBRARIES laiue_audio)
    if(TARGET laiue_audio_pack)
        laiue_add_harness(laiue_audio_pack_benchmark AudioPackBenchmarkEntryPoint
            audio_pack_benchmark.c LIBRARIES laiue_audio laiue_audio_pack laiue_mod laiue_content)
    endif()
endif()

# Graphics.
if(TARGET laiue_mesher AND TARGET laiue_numeric)
    laiue_add_harness(laiue_mesher_benchmark MesherBenchmarkEntryPoint mesher_benchmark.c
        LIBRARIES laiue_mesher laiue_world laiue_numeric)
endif()
if(TARGET laiue_mesher AND TARGET laiue_audio)
    laiue_add_harness(laiue_benchmark EngineBenchmarkEntryPoint engine_benchmark.c
        LIBRARIES laiue_audio laiue_mesher laiue_world laiue_numeric)
endif()
if(TARGET laiue_voxel_render AND TARGET laiue_mesher)
    laiue_add_harness(laiue_streaming_benchmark StreamingBenchmarkEntryPoint streaming_benchmark.c
        LIBRARIES laiue_voxel_render laiue_world laiue_mesher laiue_numeric)
endif()
if(TARGET laiue_scene)
    laiue_add_harness(laiue_raycast_benchmark RaycastBenchmarkEntryPoint raycast_benchmark.c
        LIBRARIES laiue_scene laiue_scene_math laiue_world laiue_voxel_raycast laiue_numeric)
    laiue_add_harness(laiue_panorama_benchmark PanoramaBenchmarkEntryPoint panorama_benchmark.c
        LIBRARIES laiue_scene laiue_scene_math)
endif()
if(TARGET laiue_render)
    laiue_add_harness(laiue_renderer_submit_benchmark RendererSubmitBenchmarkEntryPoint
        renderer_submit_benchmark.c LIBRARIES laiue_render)
    laiue_add_harness(laiue_generic_descriptor_benchmark GenericDescriptorBenchmarkEntryPoint
        generic_descriptor_benchmark.c LIBRARIES laiue_render)
    if(TARGET laiue_media_support)
        laiue_add_harness(laiue_texture_build_benchmark TextureBuildBenchmarkEntryPoint
            texture_build_benchmark.c
            "${laiue_src}/graphics/render/content_provider.c"
            "${laiue_src}/graphics/render/texture_build.c"
            STATIC INCLUDES "${laiue_src}" LIBRARIES laiue_content laiue::media_support)
    endif()
    if(TARGET laiue_bootstrap AND WIN32 AND LAIUE_RENDER_HAS_D3D12 AND
       LAIUE_MODULE_LIBRARY_TYPE_RESOLVED STREQUAL "SHARED")
        laiue_add_harness(laiue_graphics_geometry_d3d12_benchmark GraphicsGeometryBenchmarkEntryPoint
            graphics_geometry_benchmark.c BOOTSTRAP DEPENDS laiue_render
            LIBRARIES user32 DEFINITIONS LAIUE_BENCHMARK_D3D12=1)
    endif()
    if(TARGET laiue_bootstrap AND LAIUE_RENDER_HAS_VULKAN_TARGET AND
       LAIUE_MODULE_LIBRARY_TYPE_RESOLVED STREQUAL "SHARED")
        laiue_add_harness(laiue_graphics_geometry_benchmark GraphicsGeometryBenchmarkEntryPoint
            graphics_geometry_benchmark.c BOOTSTRAP DEPENDS laiue_render)
        if(TARGET laiue_mesh_world AND TARGET laiue_mesh_world_render)
            laiue_add_harness(laiue_mesh_world_render_benchmark MeshWorldRenderBenchmarkEntryPoint
                mesh_world_render_benchmark.c BOOTSTRAP
                INCLUDES "${laiue_src}/graphics" "${laiue_src}/simulation" "${laiue_src}/modding"
                DEPENDS laiue_render laiue_mesh_world laiue_mesh_world_render)
        endif()
    endif()
endif()

# Every benchmark of this configuration behind one target, so CI compiles all
# of them and none falls behind the engine.
get_property(laiue_benchmark_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
add_custom_target(laiue_benchmarks)
add_dependencies(laiue_benchmarks ${laiue_benchmark_targets})
