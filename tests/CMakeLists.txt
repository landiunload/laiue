option(LAIUE_REQUIRE_VULKAN_TEST_DRIVER
    "Fail Vulkan offscreen tests instead of skipping when no driver is available" OFF)
option(LAIUE_REQUIRE_D3D12_TEST_DRIVER
    "Fail D3D12 geometry tests instead of skipping when no driver is available" OFF)
# Тесты уже считают "Validation Error" провалом, поэтому Khronos validation
# layer превращает их в проверку spec-корректности. Нужен Vulkan SDK.
option(LAIUE_VULKAN_VALIDATION
    "Run Vulkan renderer tests under VK_LAYER_KHRONOS_validation" OFF)
if(LAIUE_REQUIRE_VULKAN_TEST_DRIVER AND
   NOT (TARGET laiue_render AND LAIUE_RENDER_HAS_VULKAN_TARGET))
    message(FATAL_ERROR "LAIUE_REQUIRE_VULKAN_TEST_DRIVER requires the Vulkan render target")
endif()
if(LAIUE_REQUIRE_D3D12_TEST_DRIVER AND
   NOT (TARGET laiue_render AND LAIUE_RENDER_HAS_D3D12 AND WIN32))
    message(FATAL_ERROR "LAIUE_REQUIRE_D3D12_TEST_DRIVER requires the Windows D3D12 render target")
endif()

set(laiue_src "${PROJECT_SOURCE_DIR}/src")
set(laiue_walk_example "${PROJECT_SOURCE_DIR}/examples/walk")
if(LAIUE_MODULE_LIBRARY_TYPE_RESOLVED STREQUAL "SHARED")
    set(laiue_shared_modules ON)
else()
    set(laiue_shared_modules OFF)
endif()

# GPU tests fail on validation errors. Exit code 125 reports a missing driver
# and counts as a skip unless the driver is required.
function(laiue_set_gpu_test_properties require_driver)
    set_tests_properties(${ARGN} PROPERTIES FAIL_REGULAR_EXPRESSION "Validation Error")
    if(NOT require_driver)
        set_tests_properties(${ARGN} PROPERTIES SKIP_RETURN_CODE 125)
    endif()
endfunction()

function(laiue_add_vulkan_validation)
    if(LAIUE_VULKAN_VALIDATION)
        set(environment "VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation")
        if(DEFINED ENV{VULKAN_SDK})
            list(APPEND environment "VK_LAYER_PATH=$ENV{VULKAN_SDK}/Bin")
        endif()
        set_property(TEST ${ARGN} APPEND PROPERTY ENVIRONMENT ${environment})
    endif()
endfunction()

# Тест диагностического модуля: как и сам модуль, не собирается и не
# запускается в Release и MinSizeRel.
function(laiue_add_diagnostics_test target_name windows_entry test_name)
    laiue_add_harness(${target_name} ${windows_entry} ${ARGN})
    set_target_properties(${target_name} PROPERTIES EXCLUDE_FROM_ALL FALSE)
    laiue_exclude_from_release(${target_name})
    add_test(NAME ${test_name} COMMAND ${target_name} CONFIGURATIONS Debug RelWithDebInfo)
endfunction()

# Native fixtures load like mods: no CRT entry point and explicit exports only.
function(laiue_add_test_module target_name)
    add_library(${target_name} SHARED ${ARGN})
    target_include_directories(${target_name} PRIVATE
        "${PROJECT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(${target_name} PRIVATE laiue_common)
    if(WIN32)
        target_link_options(${target_name} PRIVATE /NOENTRY)
    else()
        set_target_properties(${target_name} PROPERTIES
            C_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN YES)
    endif()
endfunction()

# Shared modules export only the public ABI and have no load-time imports of
# each other, so removing one artifact never breaks the rest.
if(laiue_shared_modules AND (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE))
    if(APPLE)
        set(laiue_exports_check check_macho_exports.cmake)
    else()
        set(laiue_exports_check check_elf_exports.cmake)
    endif()
    foreach(runtime_target IN LISTS LAIUE_RUNTIME_TARGETS)
        add_test(NAME "laiue.abi.${runtime_target}.exports"
            COMMAND "${CMAKE_COMMAND}"
                "-DNM_TOOL=${CMAKE_NM}"
                "-DLIBRARY_FILE=$<TARGET_FILE:${runtime_target}>"
                -P "${PROJECT_SOURCE_DIR}/tools/${laiue_exports_check}")
        if(NOT APPLE)
            add_test(NAME "laiue.abi.${runtime_target}.imports"
                COMMAND "${CMAKE_COMMAND}"
                    "-DREADELF_TOOL=${CMAKE_READELF}"
                    "-DBINARY_FILE=$<TARGET_FILE:${runtime_target}>"
                    -P "${PROJECT_SOURCE_DIR}/tools/check_elf_imports.cmake")
        endif()
    endforeach()
    if(NOT APPLE AND TARGET laiue_walk)
        add_test(NAME laiue.example.walk_imports
            COMMAND "${CMAKE_COMMAND}"
                "-DREADELF_TOOL=${CMAKE_READELF}"
                "-DBINARY_FILE=$<TARGET_FILE:laiue_walk>"
                -P "${PROJECT_SOURCE_DIR}/tools/check_elf_imports.cmake")
    endif()
endif()

# memset, memcpy, memmove and memcmp of the Windows no-CRT runtime; other
# platforms take them from libc.
if(LAIUE_PLATFORM_WINDOWS)
    laiue_add_harness(laiue_runtime_memory_test RuntimeMemoryTestEntryPoint
        runtime_memory_test.c TEST laiue.runtime.memory TIMEOUT 60)
endif()

# The crash report every harness installs. The harness crashes on purpose, so
# a script runs it and checks the report; sanitizers print their own.
if(NOT (LAIUE_ENABLE_SANITIZERS OR LAIUE_BUILD_FUZZERS))
    laiue_add_harness(laiue_crash_report_test CrashReportTestEntryPoint crash_report_test.c)
    set_target_properties(laiue_crash_report_test PROPERTIES EXCLUDE_FROM_ALL FALSE)
    add_test(NAME laiue.harness.crash_report
        COMMAND "${CMAKE_COMMAND}" "-DHARNESS=$<TARGET_FILE:laiue_crash_report_test>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/run_crash_report_test.cmake")
    set_tests_properties(laiue.harness.crash_report PROPERTIES TIMEOUT 120)
endif()

laiue_add_harness(laiue_arena_test ArenaTestEntryPoint arena_test.c TEST laiue.arena.scopes)
laiue_add_harness(laiue_config_test ConfigTestEntryPoint config_test.c TEST laiue.config.slices)
laiue_add_harness(laiue_read_window_test ReadWindowTestEntryPoint read_window_test.c
    TEST laiue.read_window.ranges)
laiue_add_harness(laiue_write_buffer_test WriteBufferTestEntryPoint write_buffer_test.c
    TEST laiue.write_buffer.stream)
laiue_add_harness(laiue_flow_test FlowTestEntry flow_test.c TEST laiue.flow.transitions)

# Platform.
if(WIN32 AND TARGET laiue_window)
    # Intercept desktop-wide cursor calls only in this test's copy of window.c.
    set(cursor_test_header "${CMAKE_CURRENT_SOURCE_DIR}/window_cursor_test.h")
    if(MSVC)
        set(cursor_test_include "/FI${cursor_test_header}")
    else()
        set(cursor_test_include "-include;${cursor_test_header}")
    endif()
    set_source_files_properties("${laiue_src}/platform/window.c" PROPERTIES
        COMPILE_OPTIONS "${cursor_test_include}")
    laiue_add_harness(laiue_window_cursor_test WindowCursorTestEntryPoint "${laiue_src}/platform/window.c"
        STATIC LIBRARIES laiue::platform_support user32 gdi32 dwmapi
        TEST laiue.platform.window_cursor TIMEOUT 20)
endif()
laiue_add_harness(laiue_platform_crypto_test PlatformCryptoTestEntry platform_crypto_test.c
    TEST laiue.platform.crypto)
laiue_add_harness(laiue_platform_file_test PlatformFileTestEntryPoint platform_file_test.c
    TEST laiue.platform.file TIMEOUT 20)
if(LAIUE_PLATFORM_POSIX OR LAIUE_PLATFORM_EXTERNAL)
    set_tests_properties(laiue.platform.file PROPERTIES
        ENVIRONMENT "LAIUE_PLATFORM_FILE_TEST_ROOT=/tmp")
endif()
laiue_add_harness(laiue_platform_threading_test PlatformThreadingTestEntryPoint
    platform_threading_test.c TEST laiue.platform.threading)
if(TARGET laiue_guardian)
    if(LAIUE_PLATFORM_WINDOWS)
        laiue_add_harness(laiue_guardian_windows_test GuardianWindowsTestEntryPoint
            guardian_windows_test.c LIBRARIES user32 shell32 DEPENDS laiue_guardian
            TEST laiue.guardian.recovery TIMEOUT 40)
    else()
        laiue_add_harness(laiue_guardian_x11_test GuardianX11TestEntryPoint
            guardian_x11_test.c LIBRARIES X11::X11 DEPENDS laiue_guardian
            TEST laiue.guardian.recovery TIMEOUT 40 PROPERTIES SKIP_RETURN_CODE 125)
    endif()
endif()
laiue_add_harness(laiue_frame_guard_test FrameGuardTestEntryPoint frame_guard_test.c
    LIBRARIES laiue::platform_support TEST laiue.platform.frame_guard TIMEOUT 30)
target_sources(laiue_frame_guard_test PRIVATE "${laiue_src}/platform/frame_guard.c")
# Reads the options of an open socket from the system, so it knows the built-in
# backends only: an external adapter keeps its own socket behind the handle.
if(NOT LAIUE_PLATFORM_EXTERNAL)
    laiue_add_harness(laiue_platform_socket_test PlatformSocketTestEntryPoint
        platform_socket_test.c LIBRARIES laiue::platform_support
        TEST laiue.platform.socket TIMEOUT 60)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(laiue_platform_socket_test PRIVATE LAIUE_TEST_ATOMIC_SOCKET=1)
        target_link_options(laiue_platform_socket_test PRIVATE "-Wl,--wrap=socket")
    endif()
endif()
if(LAIUE_PLATFORM_WINDOWS)
    laiue_add_harness(laiue_efficiency_windows_test EfficiencyWindowsTestEntryPoint
        efficiency_windows_test.c TEST laiue.platform.efficiency_mode)
endif()
# Windows hashes through BCrypt, so the portable sha256.c is compiled in here.
set(laiue_sha256_sources sha256_test.c)
if(LAIUE_PLATFORM_WINDOWS)
    list(APPEND laiue_sha256_sources "${laiue_src}/platform/sha256.c")
endif()
laiue_add_harness(laiue_sha256_test Sha256TestEntryPoint ${laiue_sha256_sources}
    INCLUDES "${laiue_src}" TEST laiue.platform.sha256 TIMEOUT 60)
# The characters X11 keysyms type. The table is portable, so every platform
# checks it, not only the ones with X11.
laiue_add_harness(laiue_keysym_test KeysymTestEntryPoint keysym_test.c
    "${laiue_src}/platform/keysym.c" INCLUDES "${laiue_src}" TEST laiue.platform.keysym)
laiue_add_harness(laiue_task_queue_test TaskQueueTestEntry task_queue_test.c
    LIBRARIES laiue::task laiue::platform_support TEST laiue.task.queue TIMEOUT 40)
laiue_add_harness(laiue_task_queue_start_test TaskQueueStartEntry task_queue_start_test.c
    STATIC LIBRARIES laiue::platform_support TEST laiue.task.queue_start TIMEOUT 30)
laiue_add_harness(laiue_task_pool_test TaskPoolTestEntryPoint task_pool_test.c
    LIBRARIES laiue::task laiue::platform_support TEST laiue.task.pool TIMEOUT 20)

# Keep fault injection local to this copy of the pool.
configure_file("${laiue_src}/jobs/task/task_pool.c"
    "${CMAKE_CURRENT_BINARY_DIR}/task_pool_start_subject.c" COPYONLY)
add_library(laiue_task_pool_start_subject OBJECT
    "${CMAKE_CURRENT_BINARY_DIR}/task_pool_start_subject.c")
target_link_libraries(laiue_task_pool_start_subject PRIVATE laiue_common)
target_compile_definitions(laiue_task_pool_start_subject PRIVATE
    LAIUE_STATIC=1 PlatformAllocate=PoolAllocate PlatformFree=PoolRelease
    PlatformMutexInitialize=PoolMutexInit PlatformMutexDestroy=PoolMutexDestroy
    PlatformConditionVariableInitialize=PoolConditionInit
    PlatformConditionVariableDestroy=PoolConditionDestroy
    PlatformThreadStart=PoolThreadStart PlatformThreadJoin=PoolThreadJoin)
laiue_add_harness(laiue_task_pool_start_test TaskPoolStartEntry task_pool_start_test.c
    $<TARGET_OBJECTS:laiue_task_pool_start_subject>
    STATIC LIBRARIES laiue::platform_support TEST laiue.task.pool_start TIMEOUT 30)

if(TARGET laiue_csv)
    laiue_add_harness(laiue_csv_test CsvTestEntryPoint csv_test.c
        LIBRARIES laiue::csv TEST laiue.csv.stream)
endif()
if(TARGET laiue_json)
    laiue_add_harness(laiue_json_test JsonTestEntryPoint json_test.c
        LIBRARIES laiue::json TEST laiue.json.writer)
    laiue_add_harness(laiue_json_read_test JsonReadTestEntryPoint json_read_test.c
        LIBRARIES laiue::json TEST laiue.json.reader)
endif()

if(TARGET laiue_deadline)
    laiue_add_harness(laiue_deadline_test DeadlineTestEntryPoint deadline_test.c
        LIBRARIES laiue::deadline TEST laiue.deadline.queue)
endif()
if(TARGET laiue_channel)
    laiue_add_harness(laiue_channel_test ChannelTestEntryPoint channel_test.c
        LIBRARIES laiue::channel laiue::platform_support TEST laiue.channel.fifo TIMEOUT 30)
    laiue_add_harness(laiue_channel_rollover_test ChannelRolloverTestEntryPoint
        channel_rollover_test.c STATIC LIBRARIES laiue::platform_support TEST laiue.channel.rollover)
endif()
if(TARGET laiue_snapshot)
    laiue_add_harness(laiue_snapshot_test SnapshotTestEntryPoint snapshot_test.c
        LIBRARIES laiue::snapshot laiue::platform_support TEST laiue.snapshot.latest TIMEOUT 30)
endif()
if(TARGET laiue_channel AND TARGET laiue_snapshot)
    laiue_add_harness(laiue_handoff_storage_test HandoffStorageEntryPoint handoff_storage_test.c
        STATIC LIBRARIES laiue::platform_support TEST laiue.handoff.storage)
endif()

# Persist.
if(TARGET laiue_auth)
    laiue_add_harness(laiue_auth_test AuthTestEntry auth_test.c
        LIBRARIES laiue_auth TEST laiue.auth.provider)
endif()

if(TARGET laiue_http)
    laiue_add_harness(laiue_http_test HttpTestEntryPoint http_test.c
        LIBRARIES laiue_http laiue::platform_support TEST laiue.http.loopback TIMEOUT 30)
endif()

if(TARGET laiue_kv)
    laiue_add_harness(laiue_task_queue_kv_test TaskQueueKvTestEntry task_queue_kv_test.c
        LIBRARIES laiue::task laiue::kv laiue::journal laiue::platform_support
        TEST laiue.task.queue_kv TIMEOUT 60)
    laiue_add_harness(laiue_kv_snapshot_test KvSnapshotTestEntry kv_snapshot_test.c
        LIBRARIES laiue::kv laiue::journal laiue::platform_support TEST laiue.kv.snapshot TIMEOUT 60)
    laiue_add_harness(laiue_kv_test KvTestEntry kv_test.c
        LIBRARIES laiue::kv laiue::journal laiue::platform_support TEST laiue.kv.transactions TIMEOUT 60)
    configure_file("${laiue_src}/kv/kv.c" "${CMAKE_CURRENT_BINARY_DIR}/kv_index_subject.c" COPYONLY)
    add_library(laiue_kv_index_subject OBJECT "${CMAKE_CURRENT_BINARY_DIR}/kv_index_subject.c")
    target_link_libraries(laiue_kv_index_subject PRIVATE laiue_common)
    target_compile_definitions(laiue_kv_index_subject PRIVATE
        LAIUE_STATIC=1 PlatformAllocate=KvIndexAllocate
        PlatformFree=KvIndexFree)
    laiue_add_harness(laiue_kv_index_test KvIndexTestEntry
        kv_index_test.c $<TARGET_OBJECTS:laiue_kv_index_subject>
        STATIC TEST laiue.kv.index TIMEOUT 60)
    laiue_add_harness(laiue_kv_recovery_test KvRecoveryTestEntry kv_recovery_test.c
        LIBRARIES laiue::kv laiue::journal laiue::platform_support TEST laiue.kv.recovery TIMEOUT 60)
endif()

if(TARGET laiue_journal)
    laiue_add_harness(laiue_journal_test JournalTestEntryPoint journal_test.c
        LIBRARIES laiue::journal laiue::platform_support TEST laiue.journal.roundtrip TIMEOUT 90)
    laiue_add_harness(laiue_journal_process_test JournalProcessEntryPoint journal_process.c
        LIBRARIES laiue::journal laiue::platform_support TEST laiue.journal.process TIMEOUT 45)
    # Redirect I/O only in the test copy of the journal.
    configure_file("${laiue_src}/journal/journal.c"
        "${CMAKE_CURRENT_BINARY_DIR}/journal_fault_subject.c" COPYONLY)
    add_library(laiue_journal_fault_subject OBJECT
        "${CMAKE_CURRENT_BINARY_DIR}/journal_fault_subject.c")
    target_link_libraries(laiue_journal_fault_subject PRIVATE laiue_common)
    target_compile_definitions(laiue_journal_fault_subject PRIVATE LAIUE_STATIC=1
        PlatformJournalRead=JournalTestRead PlatformJournalAppend=JournalTestAppend
        PlatformJournalSync=JournalTestSync PlatformAllocate=JournalTestAllocate)
    laiue_add_harness(laiue_journal_fault_test JournalFaultTestEntryPoint
        journal_fault_test.c $<TARGET_OBJECTS:laiue_journal_fault_subject>
        STATIC LIBRARIES laiue::platform_support TEST laiue.journal.recovery TIMEOUT 30)
endif()

laiue_add_harness(laiue_persist_test PersistTestEntryPoint persist_test.c
    LIBRARIES laiue::persist laiue::task laiue::platform_support
    TEST laiue.persist.roundtrip TIMEOUT 120)

configure_file("${laiue_src}/persist/persist_document.c"
    "${CMAKE_CURRENT_BINARY_DIR}/persist_failure_document.c" COPYONLY)
add_library(laiue_persist_failure_subject OBJECT
    "${CMAKE_CURRENT_BINARY_DIR}/persist_failure_document.c")
target_link_libraries(laiue_persist_failure_subject PRIVATE laiue_common)
target_compile_definitions(laiue_persist_failure_subject PRIVATE
    LAIUE_STATIC=1 PlatformAllocate=PersistTestAllocate
    PlatformReallocate=PersistTestReallocate PlatformFree=PersistTestFree)
laiue_add_harness(laiue_persist_failure_test PersistFailureTestEntryPoint
    persist_failure_test.c $<TARGET_OBJECTS:laiue_persist_failure_subject>
    STATIC LIBRARIES laiue::platform_support TEST laiue.persist.allocation_failure)

# Count and fail file operations without instrumenting the shipped module.
set(laiue_persist_io_sources)
foreach(source save reader document crc lz)
    configure_file("${laiue_src}/persist/persist_${source}.c"
        "${CMAKE_CURRENT_BINARY_DIR}/persist_io_${source}.c" COPYONLY)
    list(APPEND laiue_persist_io_sources "${CMAKE_CURRENT_BINARY_DIR}/persist_io_${source}.c")
endforeach()
add_library(laiue_persist_io_subject OBJECT ${laiue_persist_io_sources})
target_link_libraries(laiue_persist_io_subject PRIVATE laiue_common)
target_compile_definitions(laiue_persist_io_subject PRIVATE
    LAIUE_STATIC=1 PlatformFileWrite=PersistTestWrite PlatformFileFlush=PersistTestFlush
    PlatformFileReadAt=PersistTestReadAt PlatformAllocate=PersistIoAllocate)
laiue_add_harness(laiue_persist_io_test PersistIoTestEntryPoint
    persist_io_test.c $<TARGET_OBJECTS:laiue_persist_io_subject>
    STATIC LIBRARIES laiue::platform_support TEST laiue.persist.section_io)

if(TARGET laiue_latency)
    laiue_add_harness(laiue_latency_test LatencyTestEntryPoint latency_test.c
        LIBRARIES laiue::latency TEST laiue.latency.window)
endif()

# Frame monitor: debug-only diagnostics.
if(TARGET laiue_frame_monitor)
    laiue_add_diagnostics_test(laiue_frame_monitor_test FrameMonitorTestEntryPoint
        laiue.diagnostics.frame_monitor frame_monitor_test.c
        LIBRARIES laiue::frame_monitor laiue::platform_support)
    laiue_add_diagnostics_test(laiue_frame_monitor_memory_test FrameMonitorMemoryEntry
        laiue.diagnostics.zone_storage frame_monitor_memory_test.c
        STATIC LIBRARIES laiue::platform_support)
endif()

# Navigation.
if(TARGET laiue_navigation)
    laiue_add_harness(laiue_navigation_test NavigationTestEntryPoint navigation_test.c
        LIBRARIES laiue::navigation laiue::task laiue::platform_support
        TEST laiue.navigation.paths TIMEOUT 120)
    laiue_add_harness(laiue_navigation_sight_test NavigationSightEntry navigation_sight_test.c
        LIBRARIES laiue::navigation TEST laiue.navigation.sight_tree)
    laiue_add_harness(laiue_navigation_clearance_test NavigationClearanceEntry navigation_clearance_test.c
        LIBRARIES laiue::navigation TEST laiue.navigation.clearance)
    laiue_add_harness(laiue_route_scene_test RouteSceneEntry route_scene_test.c
        LIBRARIES laiue::navigation laiue::math_support TEST laiue.navigation.route_scene)
    laiue_add_harness(laiue_navigation_query_test NavigationQueryTestEntryPoint
        navigation_query_test.c "${laiue_src}/simulation/navigation/nav_query.c"
        STATIC INCLUDES "${laiue_src}/simulation" TEST laiue.navigation.query_state)
    laiue_add_harness(laiue_navigation_sqrt_test NavigationSqrtTestEntryPoint
        navigation_sqrt_test.c "${laiue_src}/simulation/navigation/nav_query.c"
        STATIC INCLUDES "${laiue_src}/simulation" TEST laiue.navigation.integer_sqrt)
    # Allocation faults are injected only into copies of the production bodies.
    set(laiue_navigation_failure_sources)
    foreach(source nav_graph nav_grid nav_query nav_clearance)
        configure_file("${laiue_src}/simulation/navigation/${source}.c"
            "${CMAKE_CURRENT_BINARY_DIR}/navigation_failure_${source}.c" COPYONLY)
        list(APPEND laiue_navigation_failure_sources
            "${CMAKE_CURRENT_BINARY_DIR}/navigation_failure_${source}.c")
    endforeach()
    add_library(laiue_navigation_failure_subject OBJECT ${laiue_navigation_failure_sources})
    target_link_libraries(laiue_navigation_failure_subject PRIVATE laiue_common)
    target_compile_definitions(laiue_navigation_failure_subject PRIVATE
        LAIUE_STATIC=1
        PlatformAllocate=NavigationTestAllocate PlatformReallocate=NavigationTestReallocate
        PlatformFree=NavigationTestFree)
    laiue_add_harness(laiue_navigation_failure_test NavigationFailureTestEntryPoint
        navigation_failure_test.c $<TARGET_OBJECTS:laiue_navigation_failure_subject>
        STATIC TEST laiue.navigation.allocation_failure TIMEOUT 60)
endif()

# Crypto. The native test links the library; the portable one compiles the
# sources over the portable 128-bit product, which the build otherwise
# replaces with __int128 or MSVC intrinsics.
laiue_add_harness(laiue_crypto_test CryptoTestEntryPoint crypto_test.c
    LIBRARIES laiue::crypto_support TEST laiue.crypto.signatures TIMEOUT 120)
laiue_add_harness(laiue_crypto_portable_test CryptoTestEntryPoint crypto_test.c
    "${laiue_src}/core/crypto/sha512.c" "${laiue_src}/core/crypto/scalar25519.c"
    "${laiue_src}/core/crypto/ed25519.c" DEFINITIONS LAIUE_CRYPTO_PORTABLE=1
    TEST laiue.crypto.signatures_portable TIMEOUT 120)

# Net. The primitives are internal, so their test compiles the source itself.
laiue_add_harness(laiue_net_crypto_test NetCryptoTestEntryPoint net_crypto_test.c
    "${laiue_src}/net/net_crypto.c" STATIC TEST laiue.net.crypto TIMEOUT 120)
# The same checks without vectors and over the portable 128-bit product, which
# the build otherwise replaces with SIMD, __int128 or MSVC intrinsics.
laiue_add_harness(laiue_net_crypto_portable_test NetCryptoTestEntryPoint net_crypto_test.c
    "${laiue_src}/net/net_crypto.c" STATIC DEFINITIONS LAIUE_CRYPTO_PORTABLE=1
    TEST laiue.net.crypto_portable TIMEOUT 120)
laiue_add_harness(laiue_net_channel_test NetChannelTestEntryPoint net_channel_test.c
    "${laiue_src}/net/net_channel.c" "${laiue_src}/net/net_wire.c" STATIC
    LIBRARIES laiue::platform_support TEST laiue.net.channel TIMEOUT 120)
laiue_add_harness(laiue_net_congestion_test NetCongestionTestEntryPoint net_congestion_test.c
    "${laiue_src}/net/net_congestion.c" STATIC TEST laiue.net.congestion TIMEOUT 120)
laiue_add_harness(laiue_net_bbr_test NetBbrTestEntryPoint net_bbr_test.c
    "${laiue_src}/net/net_bbr.c" "${laiue_src}/net/net_rate.c" STATIC
    TEST laiue.net.bbr TIMEOUT 120)
laiue_add_harness(laiue_net_pmtu_test NetPmtuTestEntryPoint net_pmtu_test.c
    "${laiue_src}/net/net_pmtu.c" STATIC TEST laiue.net.pmtu TIMEOUT 120)
laiue_add_harness(laiue_net_test NetTestEntryPoint net_test.c
    LIBRARIES laiue::net laiue::platform_support TEST laiue.net.transport TIMEOUT 300)
if(NOT (LAIUE_PLATFORM_EXTERNAL AND NOT LAIUE_PLATFORM_ADAPTER_HAS_SOCKETS))
    laiue_add_harness(laiue_net_udp_test NetUdpTestEntryPoint net_udp_test.c
        LIBRARIES laiue::net laiue::platform_support TEST laiue.net.udp TIMEOUT 120)
endif()
# Allocation faults are injected only into copies of the endpoint sources; the
# simulator keeps the real allocator, so the network itself never fails.
set(laiue_net_failure_sources)
foreach(source net_crypto net_wire net_address net_channel net_congestion net_rate net_bbr
        net_pmtu net_packet net_handshake net_endpoint)
    configure_file("${laiue_src}/net/${source}.c"
        "${CMAKE_CURRENT_BINARY_DIR}/net_failure_${source}.c" COPYONLY)
    list(APPEND laiue_net_failure_sources "${CMAKE_CURRENT_BINARY_DIR}/net_failure_${source}.c")
endforeach()
add_library(laiue_net_failure_subject OBJECT ${laiue_net_failure_sources})
target_link_libraries(laiue_net_failure_subject PRIVATE laiue_common)
target_compile_definitions(laiue_net_failure_subject PRIVATE
    LAIUE_STATIC=1
    PlatformAllocate=NetTestAllocate PlatformReallocate=NetTestReallocate
    PlatformFree=NetTestFree)
laiue_add_harness(laiue_net_failure_test NetFailureTestEntryPoint net_failure_test.c
    "${laiue_src}/net/net_simulator.c" $<TARGET_OBJECTS:laiue_net_failure_subject>
    STATIC TEST laiue.net.allocation_failure TIMEOUT 300)
# The socketless stub is checked everywhere, not only where the build picks it.
laiue_add_harness(laiue_net_udp_none_test NetUdpNoneTestEntryPoint net_udp_none_test.c
    "${laiue_src}/net/net_udp_none.c" "${laiue_src}/net/net_address.c"
    STATIC INCLUDES "${laiue_src}" TEST laiue.net.udp_none)

# World and numeric.
laiue_add_harness(laiue_decimal_test DecimalTestEntry decimal_test.c
    LIBRARIES laiue_numeric TEST laiue.numeric.decimal)
laiue_add_harness(laiue_uint128_test UInt128TestEntry uint128_test.c
    LIBRARIES laiue_numeric TEST laiue.numeric.uint128)
laiue_add_harness(laiue_infinite_coord_test CoordTestEntryPoint infinite_coord_test.c
    LIBRARIES laiue_numeric TEST laiue.numeric.infinite_coord)
laiue_add_harness(laiue_world_provider_test WorldProviderTestEntryPoint world_provider_test.c
    LIBRARIES laiue_world laiue_numeric TEST laiue.world.provider)
laiue_add_harness(laiue_world_shift_test WorldShiftTestEntryPoint world_shift_test.c
    LIBRARIES laiue_world laiue_numeric TEST laiue.world.shift)
if(TARGET laiue_world AND laiue_shared_modules)
    laiue_add_harness(laiue_world_module_test WorldModuleTestEntryPoint world_module_test.c
        BOOTSTRAP DEPENDS laiue_world TEST laiue.world.module)
endif()

# Physics.
laiue_add_harness(laiue_physics_test PhysicsTestEntryPoint physics_test.c
    LIBRARIES laiue_physics laiue_numeric TEST laiue.physics.voxel_body)
laiue_add_harness(laiue_physics_determinism_test PhysicsDeterminismTestEntryPoint
    physics_determinism_test.c LIBRARIES laiue_physics laiue_numeric laiue_world
    TEST laiue.physics.determinism)
laiue_add_harness(laiue_rigid_body_test RigidBodyTestEntryPoint rigid_body_test.c
    LIBRARIES laiue_physics laiue_numeric TEST laiue.physics.rigid_body)
laiue_add_harness(laiue_rigid_velocity_add_test RigidVelocityAddTestEntryPoint
    rigid_velocity_add_test.c LIBRARIES laiue_physics laiue_numeric
    TEST laiue.physics.velocity_add)
laiue_add_harness(laiue_rigid_solver_test RigidSolverTestEntryPoint rigid_solver_test.c
    LIBRARIES laiue_physics laiue_numeric TEST laiue.physics.rigid_solver)
laiue_add_harness(laiue_rigid_cache_test RigidCacheTestEntryPoint rigid_cache_test.c
    LIBRARIES laiue_physics laiue_numeric TEST laiue.physics.rigid_cache)
laiue_add_harness(laiue_rigid_broadphase_test RigidBroadphaseTestEntryPoint
    rigid_broadphase_test.c LIBRARIES laiue_physics laiue_numeric
    TEST laiue.physics.rigid_broadphase)
laiue_add_harness(laiue_rigid_broadphase_scale_test RigidBroadphaseScaleTestEntryPoint
    rigid_broadphase_scale_test.c LIBRARIES laiue_physics laiue_numeric
    TEST laiue.physics.rigid_broadphase_scale TIMEOUT 180)
laiue_add_harness(laiue_rigid_parallel_test RigidParallelTestEntryPoint rigid_parallel_test.c
    LIBRARIES laiue::physics laiue::numeric laiue::task
    TEST laiue.physics.rigid_parallel TIMEOUT 180)
laiue_add_harness(laiue_rigid_compound_test RigidCompoundTestEntryPoint rigid_compound_test.c
    LIBRARIES laiue::physics laiue::numeric laiue::task
    TEST laiue.physics.rigid_compound TIMEOUT 120)
laiue_add_harness(laiue_compound_shape_test CompoundShapeTestEntryPoint compound_shape_test.c
    LIBRARIES laiue::physics TEST laiue.physics.compound_shape TIMEOUT 30)
laiue_add_harness(laiue_compound_overlap_test CompoundOverlapTestEntryPoint
    compound_overlap_test.c LIBRARIES laiue::physics
    TEST laiue.physics.compound_overlap TIMEOUT 60)
# The private spatial helper is tested directly; it is not part of the SDK ABI.
laiue_add_harness(laiue_compound_bvh_test CompoundBvhTestEntryPoint compound_bvh_test.c
    "${laiue_src}/simulation/physics/compound_bvh.c" PRECISE_FP LIBRARIES laiue::physics
    TEST laiue.physics.compound_bvh TIMEOUT 30 PROPERTIES RUN_SERIAL TRUE)
laiue_add_harness(laiue_ragdoll_test RagdollTestEntryPoint ragdoll_test.c
    LIBRARIES laiue_walk_common laiue::physics laiue::numeric laiue::math_support
    TEST laiue.physics.ragdoll TIMEOUT 90)
if(TARGET laiue_physics AND laiue_shared_modules)
    laiue_add_harness(laiue_physics_module_test PhysicsModuleTestEntryPoint
        physics_module_test.c BOOTSTRAP DEPENDS laiue_physics laiue_numeric laiue_task
        TEST laiue.physics.module)
endif()

# Content, modules and mods.
laiue_add_harness(laiue_content_format_test ContentFormatTestEntryPoint content_format_test.c
    LIBRARIES laiue_content TEST laiue.content.format)
laiue_add_harness(laiue_content_catalog_test ContentCatalogTestEntryPoint
    content_catalog_test.c LIBRARIES laiue_content TEST laiue.content.catalog)
# Gate the first read in a private loader to control dispatch order exactly.
configure_file("${laiue_src}/assets/content/content_loader.c"
    "${CMAKE_CURRENT_BINARY_DIR}/content_loader_subject.c" COPYONLY)
laiue_add_harness(laiue_content_loader_test ContentLoaderTestEntryPoint
    content_loader_test.c "${CMAKE_CURRENT_BINARY_DIR}/content_loader_subject.c"
    STATIC LIBRARIES laiue_content
    DEFINITIONS PlatformGetPathInformationUtf8=LoaderTestInfo
        PlatformFileOpenRead=LoaderTestOpen PlatformFileReadAt=LoaderTestRead
        PlatformFileClose=LoaderTestClose
    TEST laiue.content.loader TIMEOUT 30)
laiue_add_harness(laiue_mod_manifest_test ModManifestTestEntry mod_manifest_test.c
    LIBRARIES laiue_mod TEST laiue.mod.manifest)
laiue_add_harness(laiue_mod_manifest_scan_test ModManifestScanTestEntry
    mod_manifest_scan_test.c LIBRARIES laiue_mod TEST laiue.mod.manifest_scan)
laiue_add_harness(laiue_module_manifest_test ModuleManifestTestEntryPoint
    module_manifest_test.c BOOTSTRAP TEST laiue.mod.module_manifest)
laiue_add_harness(laiue_module_host_runtime_test ModuleHostRuntimeTestEntryPoint
    module_host_runtime_test.c BOOTSTRAP TEST laiue.mod.module_host_runtime)
if(LAIUE_NATIVE_MODS_ENABLED)
    laiue_add_harness(laiue_numeric_module_test NumericModuleTestEntryPoint
        numeric_module_test.c BOOTSTRAP DEPENDS laiue_numeric TEST laiue.mod.numeric_module)
    laiue_add_harness(laiue_task_module_test TaskModuleTestEntryPoint task_module_test.c
        BOOTSTRAP DEPENDS laiue_task TEST laiue.mod.task_module)
    laiue_add_harness(laiue_content_module_test ContentModuleTestEntryPoint
        content_module_test.c BOOTSTRAP DEPENDS laiue_content TEST laiue.mod.content_module)
    laiue_add_harness(laiue_character_module_test CharacterModuleTestEntryPoint
        character_module_test.c BOOTSTRAP LIBRARIES laiue::math_support
        DEPENDS laiue_character TEST laiue.mod.character_module)
    laiue_add_harness(laiue_voxel_module_test VoxelModuleTestEntryPoint voxel_module_test.c
        BOOTSTRAP DEPENDS laiue_voxel TEST laiue.mod.voxel_module)

    laiue_add_test_module(laiue_mod_test_extension mod_test_extension.c mod_test_service.h)
    laiue_add_harness(laiue_mod_host_test ModHostTestEntry mod_host_test.c mod_test_service.h
        LIBRARIES laiue_mod DEPENDS laiue_mod_test_extension TEST laiue.mod.host)
    laiue_add_harness(laiue_mod_host_order_test ModHostOrderTestEntry mod_host_order_test.c
        mod_test_service.h LIBRARIES laiue_mod DEPENDS laiue_mod_test_extension
        TEST laiue.mod.host_order)

    # Two modules that link no LAIUE runtime: the consumer starts only after
    # the provider publishes its service, which covers ordering, explicit
    # loading, service lookup and reverse teardown.
    laiue_add_test_module(laiue_module_provider module_provider.c)
    laiue_add_test_module(laiue_module_consumer module_consumer.c)
    laiue_add_harness(laiue_module_host_test ModuleHostTestEntryPoint module_host_test.c
        BOOTSTRAP DEPENDS laiue_module_provider laiue_module_consumer
        TEST laiue.mod.module_host)

    if(TARGET laiue_window AND laiue_shared_modules)
        laiue_add_harness(laiue_window_frames_test WindowFramesTestEntryPoint
            window_frames_test.c BOOTSTRAP LIBRARIES $<$<PLATFORM_ID:Windows>:user32>
            $<$<PLATFORM_ID:Windows>:comctl32>
            DEPENDS laiue_window
            TEST laiue.platform.window_frames TIMEOUT 30)
        set_tests_properties(laiue.platform.window_frames PROPERTIES SKIP_RETURN_CODE 125)
        if(WIN32)
            laiue_add_harness(laiue_window_dpi_test WindowDpiTestEntryPoint
                window_dpi_test.c BOOTSTRAP LIBRARIES user32 dwmapi DEPENDS laiue_window
                TEST laiue.platform.window_dpi TIMEOUT 30)
        endif()
    endif()

    if(TARGET laiue_audio AND TARGET laiue_ui AND TARGET laiue_voxel_render AND
       TARGET laiue_window AND TARGET laiue_input AND laiue_shared_modules)
        set(laiue_optional_definitions)
        set(laiue_optional_modules)
        if(TARGET laiue_audio_pack)
            list(APPEND laiue_optional_definitions LAIUE_TEST_HAS_AUDIO_PACK=1)
            list(APPEND laiue_optional_modules laiue_audio_pack)
        endif()
        if(LAIUE_RENDER_HAS_VULKAN_TARGET)
            list(APPEND laiue_optional_definitions LAIUE_TEST_HAS_VULKAN_RENDERER=1)
        endif()
        if(LAIUE_REQUIRE_VULKAN_TEST_DRIVER)
            list(APPEND laiue_optional_definitions LAIUE_TEST_REQUIRE_OFFSCREEN_DEVICE=1)
        endif()
        laiue_add_harness(laiue_optional_modules_test OptionalModulesTestEntryPoint
            optional_modules_test.c BOOTSTRAP DEFINITIONS ${laiue_optional_definitions}
            DEPENDS laiue_audio ${laiue_optional_modules} laiue_ui laiue_input laiue_window
                laiue_voxel_render laiue_scene_math laiue_scene laiue_world laiue_mesher
                laiue_render laiue_numeric laiue_content
            TEST laiue.mod.optional_components)
    endif()

    # Every built module is removed, corrupted, and corrupted while pinned as a
    # provider; only its required-dependency closure may stop with it.
    if(laiue_shared_modules)
        # Derive the matrix from this build so a new provider cannot silently
        # escape testing, and stale DLLs are never mistaken for enabled ones.
        set(matrix_core "")
        set(matrix_graphics "")
        set(matrix_diagnostics "")
        foreach(target IN LISTS LAIUE_RUNTIME_TARGETS LAIUE_RUNTIME_DIAGNOSTICS_TARGETS)
            get_target_property(name ${target} EXPORT_NAME)
            if(target IN_LIST LAIUE_RUNTIME_DIAGNOSTICS_TARGETS)
                string(APPEND matrix_diagnostics "L\"${name}\", ")
            elseif(name MATCHES "^(render|graphics_d3d12|graphics_vulkan)$")
                string(APPEND matrix_graphics "L\"${name}\", ")
            elseif(NOT name STREQUAL "mod") # The module host itself.
                string(APPEND matrix_core "L\"${name}\", ")
            endif()
        endforeach()
        file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/removal_providers.h" CONTENT
"static const wchar_t *const core[] = { @matrix_core@ };
static const wchar_t *const diagnostics[] = { @matrix_diagnostics@ NULL };
static const wchar_t *const graphics[] = { @matrix_graphics@ NULL };
" @ONLY NEWLINE_STYLE LF)
        laiue_add_harness(laiue_module_removal_matrix_test ModuleRemovalMatrixTestEntryPoint
            module_removal_matrix_test.c BOOTSTRAP DEPENDS ${LAIUE_RUNTIME_TARGETS}
            INCLUDES "${CMAKE_CURRENT_BINARY_DIR}"
            TEST laiue.mod.removal_matrix)
    endif()
else()
    laiue_add_harness(laiue_mod_host_disabled_test ModHostDisabledTestEntry
        mod_host_disabled_test.c LIBRARIES laiue_mod TEST laiue.mod.host_disabled)
endif()

# Meshing, voxel streaming and scene.
if(TARGET laiue_mesher)
    laiue_add_harness(laiue_chunk_mesher_test ChunkMesherTestEntryPoint chunk_mesher_test.c
        LIBRARIES laiue::mesher laiue::world laiue::numeric
        TEST laiue.mesh.chunk_mesher TIMEOUT 120)
    laiue_add_harness(laiue_surface_mesher_test SurfaceMesherTestEntryPoint surface_mesher_test.c
        LIBRARIES laiue::mesher TEST laiue.mesh.surface_mesher)
    if(laiue_shared_modules)
        laiue_add_harness(laiue_mesher_module_test MesherModuleTestEntryPoint
            mesher_module_test.c BOOTSTRAP DEPENDS laiue_mesher TEST laiue.mesh.module)
    endif()
endif()
if(TARGET laiue_voxel_raycast)
    laiue_add_harness(laiue_voxel_raycast_core_test VoxelRaycastCoreTestEntryPoint
        voxel_raycast_core_test.c LIBRARIES laiue_voxel_raycast laiue_world laiue_numeric
        TEST laiue.voxel.raycast_core)
    if(laiue_shared_modules)
        laiue_add_harness(laiue_voxel_raycast_module_test VoxelRaycastModuleTestEntryPoint
            voxel_raycast_module_test.c BOOTSTRAP DEPENDS laiue_voxel_raycast
            TEST laiue.voxel.raycast_module)
    endif()
endif()
if(TARGET laiue_voxel_render)
    if(TARGET laiue_voxel_raycast)
        laiue_add_harness(laiue_voxel_raycast_test VoxelRaycastTestEntryPoint
            voxel_raycast_test.c
            LIBRARIES laiue_voxel_raycast laiue_voxel_render laiue_world laiue_mesher laiue_numeric
            TEST laiue.voxel.render_raycast)
    endif()
    laiue_add_harness(laiue_voxel_raycast_dda_test VoxelRaycastDdaTestEntryPoint
        voxel_raycast_dda_test.c LIBRARIES laiue_voxel_raycast laiue_world laiue_numeric
        TEST laiue.voxel.raycast_dda)
    # Случайные переходы и блуждание по кольцу сверяются с независимым
    # эталоном множества ключей и списком отрисовки.
    laiue_add_harness(laiue_chunk_streaming_stress_test ChunkStreamingStressTestEntryPoint
        chunk_streaming_stress_test.c
        LIBRARIES laiue_voxel_render laiue_world laiue_mesher laiue_numeric
        TEST laiue.voxel.render_chunk_streaming_stress TIMEOUT 120)

    if(TARGET laiue_world AND TARGET laiue_numeric AND TARGET laiue_mesher)
        # Platform faults are injected only into copies of the production bodies.
        configure_file("${laiue_src}/graphics/voxel_render/chunk_streaming.c"
            "${CMAKE_CURRENT_BINARY_DIR}/chunk_streaming_failure_subject.c" COPYONLY)
        configure_file("${laiue_src}/graphics/mesh/chunk_mesher.c"
            "${CMAKE_CURRENT_BINARY_DIR}/chunk_streaming_failure_mesher.c" COPYONLY)
        add_library(laiue_chunk_streaming_failure_subject OBJECT
            "${CMAKE_CURRENT_BINARY_DIR}/chunk_streaming_failure_subject.c"
            "${CMAKE_CURRENT_BINARY_DIR}/chunk_streaming_failure_mesher.c")
        target_link_libraries(laiue_chunk_streaming_failure_subject PRIVATE laiue_common)
        laiue_configure_precise_fp(laiue_chunk_streaming_failure_subject)
        target_compile_definitions(laiue_chunk_streaming_failure_subject PRIVATE
            LAIUE_STATIC=1
            PlatformAllocate=StreamingTestAllocate PlatformReallocate=StreamingTestReallocate
            PlatformFree=StreamingTestFree PlatformMutexInitialize=StreamingTestMutexInitialize
            PlatformMutexDestroy=StreamingTestMutexDestroy
            PlatformConditionVariableInitialize=StreamingTestConditionInitialize
            PlatformConditionVariableDestroy=StreamingTestConditionDestroy
            PlatformThreadStart=StreamingTestThreadStart PlatformThreadJoin=StreamingTestThreadJoin)
        laiue_add_harness(laiue_chunk_streaming_failure_test ChunkStreamingFailureTestEntryPoint
            chunk_streaming_failure_test.c $<TARGET_OBJECTS:laiue_chunk_streaming_failure_subject>
            STATIC LIBRARIES laiue_world laiue_numeric
            TEST laiue.voxel.render_chunk_streaming_failure TIMEOUT 40)
    endif()
    laiue_add_harness(laiue_panorama_test PanoramaTestEntryPoint panorama_test.c
        LIBRARIES laiue_scene laiue_scene_math TEST laiue.scene.panorama)
    laiue_add_harness(laiue_scene_math_test SceneMathTestEntryPoint scene_math_test.c
        LIBRARIES laiue_scene_math TEST laiue.scene.math)
endif()

# Graphics. Driver-dependent tests skip without a GPU unless it is required.
if(TARGET laiue_render AND laiue_shared_modules)
    laiue_add_harness(laiue_frame_turn_test FrameTurnTestEntryPoint frame_turn_test.c
        TEST laiue.render.frame_turn)
    laiue_add_harness(laiue_present_clock_test PresentClockTestEntryPoint present_clock_test.c
        TEST laiue.render.present_clock)
    if(LAIUE_RENDER_HAS_VULKAN_TARGET)
        laiue_add_harness(laiue_graphics_geometry_vulkan_test GraphicsGeometryTestEntryPoint
            graphics_geometry_test.c BOOTSTRAP
            LIBRARIES $<$<PLATFORM_ID:Windows>:user32> DEPENDS laiue_render
            DEFINITIONS LAIUE_GRAPHICS_TEST_D3D12=0
                "LAIUE_GRAPHICS_TEST_REQUIRE_DRIVER=$<BOOL:${LAIUE_REQUIRE_VULKAN_TEST_DRIVER}>"
            TEST laiue.graphics.geometry_vulkan TIMEOUT 90)
        # The path of a phone below Vulkan 1.3, on any device with Vulkan.
        laiue_add_harness(laiue_graphics_geometry_vulkan_core_test
            GraphicsGeometryTestEntryPoint graphics_geometry_test.c BOOTSTRAP
            LIBRARIES $<$<PLATFORM_ID:Windows>:user32> DEPENDS laiue_render
            DEFINITIONS LAIUE_GRAPHICS_TEST_D3D12=0
                LAIUE_GRAPHICS_TEST_VULKAN_BACKEND=LAIUE_GRAPHICS_BACKEND_VULKAN_CORE
                "LAIUE_GRAPHICS_TEST_REQUIRE_DRIVER=$<BOOL:${LAIUE_REQUIRE_VULKAN_TEST_DRIVER}>"
            TEST laiue.graphics.geometry_vulkan_core TIMEOUT 90)
        laiue_add_harness(laiue_graphics_diagnostics_test GraphicsDiagnosticsTestEntryPoint
            graphics_diagnostics_test.c BOOTSTRAP DEPENDS laiue_render
            TEST laiue.graphics.diagnostics TIMEOUT 60)
        laiue_set_gpu_test_properties(${LAIUE_REQUIRE_VULKAN_TEST_DRIVER}
            laiue.graphics.geometry_vulkan laiue.graphics.geometry_vulkan_core
            laiue.graphics.diagnostics)
        laiue_add_vulkan_validation(laiue.graphics.geometry_vulkan
            laiue.graphics.geometry_vulkan_core)
    endif()
    if(LAIUE_RENDER_HAS_D3D12 AND WIN32)
        laiue_add_harness(laiue_graphics_geometry_d3d12_test GraphicsGeometryTestEntryPoint
            graphics_geometry_test.c BOOTSTRAP LIBRARIES user32 DEPENDS laiue_render
            DEFINITIONS LAIUE_GRAPHICS_TEST_D3D12=1
                "LAIUE_GRAPHICS_TEST_REQUIRE_DRIVER=$<BOOL:${LAIUE_REQUIRE_D3D12_TEST_DRIVER}>"
            TEST laiue.graphics.geometry_d3d12 TIMEOUT 90)
        laiue_set_gpu_test_properties(${LAIUE_REQUIRE_D3D12_TEST_DRIVER}
            laiue.graphics.geometry_d3d12)
        laiue_add_harness(laiue_graphics_device_lost_test GraphicsDeviceLostTestEntryPoint
            graphics_device_lost_test.c BOOTSTRAP LIBRARIES user32 d3d12 dxgi dxguid
            DEPENDS laiue_render TEST laiue.graphics.device_lost TIMEOUT 60)
        laiue_set_gpu_test_properties(${LAIUE_REQUIRE_D3D12_TEST_DRIVER}
            laiue.graphics.device_lost)
    endif()
    if(TARGET laiue_graphics_profile)
        laiue_add_diagnostics_test(laiue_graphics_profile_module_test
            GraphicsProfileModuleTestEntryPoint laiue.graphics.profile_module
            graphics_profile_module_test.c BOOTSTRAP DEPENDS laiue_graphics_profile)
    endif()
endif()
if(TARGET laiue_render)
    # The rolling GPU profile is backend-independent and needs no GPU.
    laiue_add_harness(laiue_graphics_profile_test GraphicsProfileTestEntryPoint
        graphics_profile_test.c "${laiue_src}/graphics/profile/profile.c"
        STATIC INCLUDES "${laiue_src}" TEST laiue.graphics.profile)
    laiue_add_harness(laiue_render_pack_api_test RenderPackApiTestEntryPoint
        render_pack_api_test.c LIBRARIES laiue_content laiue_render TEST laiue.render.packs)
    # The internal two-pass pack builder is compiled into the test, so it runs
    # without a GPU or new exports. Its scenario functions are noinline: Release
    # LTO must not flatten them into a __chkstk-only no-CRT entry point.
    laiue_add_harness(laiue_texture_pack_build_test TexturePackBuildTestEntryPoint
        texture_pack_build_test.c texc_fixtures.h
        "${laiue_src}/graphics/render/content_provider.c"
        "${laiue_src}/graphics/render/texture_build.c"
        INCLUDES "${laiue_src}" DEFINITIONS LAIUE_BUILD_RENDER=1
        LIBRARIES laiue_content laiue::media_support TEST laiue.render.texture_build)
endif()
laiue_add_harness(laiue_texture_pack_equivalence_test TexturePackEquivalenceTestEntryPoint
    texture_pack_equivalence_test.c
    "${laiue_src}/graphics/render/content_provider.c"
    "${laiue_src}/graphics/render/texture_pack.c"
    "${laiue_src}/graphics/render/texture_build.c"
    STATIC INCLUDES "${laiue_src}" LIBRARIES laiue_content laiue::media_support
    TEST laiue.render.texture_pack_equiv)
laiue_add_harness(laiue_shader_manifest_test ShaderManifestTestEntryPoint
    shader_manifest_test.c
    "${laiue_src}/graphics/render/content_provider.c"
    "${laiue_src}/graphics/render/shader_pack.c"
    STATIC INCLUDES "${laiue_src}" LIBRARIES laiue_content
    TEST laiue.render.shader_manifest)
if(TARGET laiue_render AND LAIUE_RENDER_HAS_VULKAN_TARGET)
    laiue_add_harness(laiue_renderer_offscreen_test RendererOffscreenTestEntryPoint
        renderer_offscreen_test.c texc_fixtures.h LIBRARIES laiue_content laiue_render
        TEST laiue.render.offscreen_frame)
    laiue_add_harness(laiue_renderer_offscreen_core_test RendererOffscreenTestEntryPoint
        renderer_offscreen_test.c texc_fixtures.h LIBRARIES laiue_content laiue_render
        DEFINITIONS TEST_VULKAN_CORE=1 TEST laiue.render.offscreen_frame_core)
    laiue_add_harness(laiue_renderer_vulkan_instance_ring_test
        RendererVulkanInstanceRingTestEntryPoint renderer_vulkan_instance_ring_test.c
        LIBRARIES laiue_render laiue_content TEST laiue.render.vulkan_instance_ring TIMEOUT 180)
    laiue_add_harness(laiue_renderer_vulkan_instance_ring_core_test
        RendererVulkanInstanceRingTestEntryPoint renderer_vulkan_instance_ring_test.c
        LIBRARIES laiue_render laiue_content
        DEFINITIONS TEST_VULKAN_BACKEND=RENDERER_BACKEND_VULKAN_CORE
        TEST laiue.render.vulkan_instance_ring_core TIMEOUT 180)
    laiue_set_gpu_test_properties(${LAIUE_REQUIRE_VULKAN_TEST_DRIVER}
        laiue.render.offscreen_frame laiue.render.offscreen_frame_core
        laiue.render.vulkan_instance_ring laiue.render.vulkan_instance_ring_core)
    # Hidden windows only; a missing driver or surface is always a skip.
    laiue_add_harness(laiue_renderer_vulkan_lifecycle_test RendererVulkanLifecycleTestEntryPoint
        renderer_vulkan_lifecycle_test.c LIBRARIES laiue_render laiue_content
        TEST laiue.render.vulkan_lifecycle TIMEOUT 180)
    laiue_add_harness(laiue_renderer_vulkan_lifecycle_core_test
        RendererVulkanLifecycleTestEntryPoint renderer_vulkan_lifecycle_test.c
        LIBRARIES laiue_render laiue_content
        DEFINITIONS TEST_VULKAN_BACKEND=RENDERER_BACKEND_VULKAN_CORE
        TEST laiue.render.vulkan_lifecycle_core TIMEOUT 180)
    laiue_set_gpu_test_properties(OFF laiue.render.vulkan_lifecycle
        laiue.render.vulkan_lifecycle_core)
    laiue_add_vulkan_validation(laiue.render.offscreen_frame laiue.render.offscreen_frame_core
        laiue.render.vulkan_instance_ring laiue.render.vulkan_instance_ring_core
        laiue.render.vulkan_lifecycle laiue.render.vulkan_lifecycle_core)
endif()
# Pipeline cache on every backend this build has; 125 means no GPU driver.
if(TARGET laiue_render)
    laiue_add_harness(laiue_pipeline_cache_test PipelineCacheTestEntryPoint
        pipeline_cache_test.c LIBRARIES laiue_render laiue_content $<$<BOOL:${WIN32}>:user32>
        TEST laiue.render.pipeline_cache TIMEOUT 120)
    laiue_set_gpu_test_properties(OFF laiue.render.pipeline_cache)
endif()
if(TARGET laiue_render AND LAIUE_RENDER_HAS_D3D12)
    if(LAIUE_RENDER_HAS_VULKAN_TARGET)
        # Both backends alternate frames in one process.
        laiue_add_harness(laiue_render_dual_backend_test RenderDualBackendTestEntryPoint
            render_dual_backend_test.c LIBRARIES laiue_render laiue_content
            TEST laiue.render.dual_backend TIMEOUT 60)
        laiue_set_gpu_test_properties(OFF laiue.render.dual_backend)
    endif()
    laiue_add_harness(laiue_renderer_instance_ring_test RendererInstanceRingTestEntryPoint
        renderer_instance_ring_test.c LIBRARIES laiue_render laiue_content
        TEST laiue.render.instance_ring TIMEOUT 60 PROPERTIES SKIP_RETURN_CODE 125)
    laiue_add_harness(laiue_renderer_d3d12_shader_contract_test
        RendererD3D12ShaderContractTestEntryPoint renderer_d3d12_shader_contract_test.c
        LIBRARIES laiue_render laiue_content
        TEST laiue.render.d3d12_shader_contract TIMEOUT 60)
    laiue_set_gpu_test_properties(${LAIUE_REQUIRE_D3D12_TEST_DRIVER}
        laiue.render.d3d12_shader_contract)
endif()
if(TARGET laiue_ui)
    laiue_add_harness(laiue_ui_test UiTestEntryPoint ui_test.c LIBRARIES laiue_ui
        TEST laiue.ui.draw_list)
    laiue_add_harness(laiue_truetype_reader_test TrueTypeReaderTestEntryPoint
        truetype_reader_test.c truetype_fixture.h LIBRARIES laiue::ui_font_support
        TEST laiue.ui.truetype_reader)
    laiue_add_harness(laiue_truetype_outline_test TrueTypeOutlineTestEntryPoint
        truetype_outline_test.c LIBRARIES laiue::ui_font_support
        TEST laiue.ui.truetype_outline)
    laiue_add_harness(laiue_truetype_components_test TrueTypeComponentsTestEntryPoint
        truetype_components_test.c LIBRARIES laiue::ui_font_support
        TEST laiue.ui.truetype_components)
    laiue_add_harness(laiue_truetype_plan_test TrueTypePlanTestEntryPoint
        truetype_plan_test.c LIBRARIES laiue::ui_font_support
        TEST laiue.ui.truetype_plan)
    laiue_add_harness(laiue_truetype_phantoms_test TrueTypePhantomsTestEntryPoint
        truetype_phantoms_test.c LIBRARIES laiue::ui_font_support
        TEST laiue.ui.truetype_phantoms)
    laiue_add_harness(laiue_truetype_xy_test TrueTypeXYTestEntryPoint
        truetype_xy_test.c PRECISE_FP LIBRARIES laiue::ui_font_support
        TEST laiue.ui.truetype_xy)
    laiue_add_harness(laiue_truetype_edges_test TrueTypeEdgesTestEntryPoint
        truetype_edges_test.c PRECISE_FP LIBRARIES laiue::ui_font_support
        TEST laiue.ui.truetype_edges)
    laiue_add_harness(laiue_truetype_coverage_test TrueTypeCoverageTestEntryPoint
        truetype_coverage_test.c PRECISE_FP LIBRARIES laiue::ui_font_support
        TEST laiue.ui.truetype_coverage)
    laiue_add_harness(laiue_truetype_atlas_test TrueTypeAtlasTestEntryPoint
        truetype_atlas_test.c LIBRARIES laiue::ui_font_support TEST laiue.ui.truetype_atlas)
    laiue_add_harness(laiue_truetype_bake_test TrueTypeBakeTestEntryPoint
        truetype_bake_test.c "${laiue_src}/ui/ui_font.c" "${laiue_src}/ui/truetype_font.c"
        STATIC PRECISE_FP LIBRARIES laiue::ui_font_support TEST laiue.ui.truetype_bake)
    if(WIN32)
        target_link_libraries(laiue_truetype_bake_test PRIVATE gdi32)
    endif()
endif()

# Состояние ввода общее для всех платформ и не требует окна: оно
# собирается в тест напрямую и проверяется везде, включая headless-сборки.
laiue_add_harness(laiue_input_state_test InputStateTestEntryPoint
    input_state_test.c "${laiue_src}/graphics/input/input_state.c"
    STATIC INCLUDES "${laiue_src}" "${laiue_src}/graphics"
    LIBRARIES laiue::math_support TEST laiue.input.state)

# Internal scalar math is independent of graphics and the native window backend.
laiue_add_harness(laiue_scalar_math_test ScalarMathTestEntryPoint scalar_math_test.c
    STATIC LIBRARIES laiue::math_support TEST laiue.math.scalar)

if(TARGET laiue_audio_pack)
    # Exercise the actual pack API with deterministic directory and allocation failures.
    configure_file("${laiue_src}/audio/audio_pack.c"
        "${CMAKE_CURRENT_BINARY_DIR}/pack_scan_subject.c" COPYONLY)
    add_library(laiue_pack_scan_subject OBJECT "${CMAKE_CURRENT_BINARY_DIR}/pack_scan_subject.c")
    target_link_libraries(laiue_pack_scan_subject PRIVATE laiue_common)
    target_compile_definitions(laiue_pack_scan_subject PRIVATE
        LAIUE_STATIC=1 PlatformAllocate=ScanAllocate PlatformReallocate=ScanReallocate
        PlatformFree=ScanFree PlatformDirectoryOpen=ScanOpen PlatformDirectoryNext=ScanNext
        PlatformDirectoryFailed=ScanFailed PlatformDirectoryClose=ScanClose)
    laiue_add_harness(laiue_pack_scan_test PackScanFailureEntry pack_scan_test.c
        "${laiue_src}/audio/audio_pack_runtime.c" $<TARGET_OBJECTS:laiue_pack_scan_subject>
        STATIC LIBRARIES laiue::media_support laiue::math_support laiue::platform_support
        TEST laiue.audio.pack_scan)
endif()

# Audio. The offscreen backend needs no sound device.
if(TARGET laiue_audio)
    laiue_add_harness(laiue_audio_api_test AudioApiTestEntryPoint audio_api_test.c
        LIBRARIES laiue_audio TEST laiue.audio.mixer)
    laiue_add_harness(laiue_audio_stream_test AudioStreamTestEntryPoint audio_stream_test.c
        LIBRARIES laiue_audio TEST laiue.audio.streaming TIMEOUT 60)
    if(TARGET laiue_audio_pack AND TARGET laiue_content AND laiue_shared_modules)
        laiue_add_harness(laiue_audio_pack_test AudioPackTestEntryPoint
            audio_pack_test.c mp3_fixtures.h BOOTSTRAP
            DEPENDS laiue_audio_pack laiue_audio laiue_content TEST laiue.audio.packs)
    endif()
    # System output is checked silently; no sound device means a skip.
    if(TARGET laiue_audio_output AND laiue_shared_modules)
        laiue_add_harness(laiue_audio_system_backend_test AudioSystemBackendTestEntryPoint
            audio_system_backend_test.c BOOTSTRAP DEPENDS laiue_audio laiue_audio_output
            TEST laiue.audio.system_backend TIMEOUT 30
            PROPERTIES SKIP_RETURN_CODE 125 RUN_SERIAL TRUE)
        # ALSA is loaded at runtime; recreating the output must not leak.
        if(LAIUE_PLATFORM_POSIX AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
            laiue_add_harness(laiue_audio_output_cycle_test AudioOutputCycleTestEntryPoint
                audio_output_cycle_test.c BOOTSTRAP DEPENDS laiue_audio_output
                TEST laiue.audio.output_cycle TIMEOUT 60)
        endif()
    endif()
endif()

# Decoders, encoders and content tools.
if(TARGET laiue_media_support)
    set(laiue_media laiue::media_support)
    laiue_add_harness(laiue_image_decode_test ImageDecodeTestEntryPoint
        image_decode_test.c texc_fixtures.h LIBRARIES ${laiue_media}
        TEST laiue.media.image_decode)
    laiue_add_harness(laiue_gif_decode_test GifDecodeTestEntryPoint
        gif_decode_test.c gif_fixtures.h texc_fixtures.h LIBRARIES ${laiue_media}
        TEST laiue.media.gif_decode)
    laiue_add_harness(laiue_image_resample_test ImageResampleTestEntryPoint
        image_resample_test.c LIBRARIES ${laiue_media} TEST laiue.media.resample)
    laiue_add_harness(laiue_image_resample_general_test ImageResampleGeneralTestEntryPoint
        image_resample_general_test.c LIBRARIES ${laiue_media}
        TEST laiue.media.resample_general TIMEOUT 180)
    laiue_add_harness(laiue_inflate_test InflateTestEntryPoint inflate_test.c inflate_fixtures.h
        LIBRARIES ${laiue_media} TEST laiue.media.inflate)
    laiue_add_harness(laiue_inflate_backref_test InflateBackrefTestEntryPoint
        inflate_backref_test.c inflate_backref_fixtures.h LIBRARIES ${laiue_media}
        TEST laiue.media.inflate_backref)
    laiue_add_harness(laiue_inflate_fast_test InflateFastTestEntryPoint inflate_fast_test.c
        LIBRARIES ${laiue_media} TEST laiue.media.inflate_fast)
    laiue_add_harness(laiue_png_filter_test PngFilterTestEntryPoint png_filter_test.c
        LIBRARIES ${laiue_media} TEST laiue.media.png_filter)
    laiue_add_harness(laiue_jpeg_reference_test JpegReferenceTestEntryPoint jpeg_reference_test.c
        LIBRARIES ${laiue_media} TEST laiue.media.jpeg_reference)
    laiue_add_harness(laiue_mp3_test Mp3TestEntryPoint mp3_test.c mp3_fixtures.h
        LIBRARIES ${laiue_media} TEST laiue.media.mp3)
    laiue_add_harness(laiue_audio_stream_decoder_test AudioStreamDecoderTestEntryPoint
        audio_stream_decoder_test.c LIBRARIES ${laiue_media} TEST laiue.media.sound_stream)
    laiue_add_harness(laiue_la_encode_test LaEncodeTestEntryPoint la_encode_test.c
        LIBRARIES ${laiue_media} TEST laiue.media.la_encode)
    laiue_add_harness(laiue_model_codec_test ModelCodecTestEntryPoint model_codec_test.c
        LIBRARIES ${laiue_media} TEST laiue.media.model_codec)
    laiue_add_harness(laiue_animation_codec_test AnimationCodecTestEntryPoint
        animation_codec_test.c LIBRARIES ${laiue_media} TEST laiue.media.animation_codec)
    laiue_add_harness(laiue_texc_test TexcTestEntryPoint texc_test.c texc_fixtures.h
        LIBRARIES ${laiue_media} TEST laiue.tools.texc)
    if(TARGET laiue_texc)
        add_test(NAME laiue.tools.texc_cli
            COMMAND "${CMAKE_COMMAND}"
                "-DTEXC=$<TARGET_FILE:laiue_texc>"
                "-DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/fuzz/corpus/image"
                "-DWORK_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/texc_test"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/run_texc_test.cmake")
        set_tests_properties(laiue.tools.texc_cli PROPERTIES TIMEOUT 60)
    endif()
    laiue_add_harness(laiue_soundc_test SoundcTestEntryPoint soundc_test.c
        LIBRARIES ${laiue_media} TEST laiue.tools.soundc)
    if(TARGET laiue_modelc)
        add_test(NAME laiue.tools.modelc
            COMMAND "${CMAKE_COMMAND}"
                "-DMODELC=$<TARGET_FILE:laiue_modelc>"
                "-DINPUT_OBJ=${CMAKE_CURRENT_SOURCE_DIR}/fuzz/corpus/model/cube.obj"
                "-DWORK_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/modelc_test"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/run_modelc_test.cmake")
    endif()
    if(TARGET laiue_model AND TARGET laiue_content AND laiue_shared_modules)
        laiue_add_harness(laiue_model_pack_test ModelPackTestEntryPoint model_pack_test.c
            BOOTSTRAP LIBRARIES laiue_model ${laiue_media}
            DEPENDS laiue_model laiue_content TEST laiue.model.packs)
    endif()
endif()

# Models and animation.
if(TARGET laiue_model)
    laiue_add_harness(laiue_model_skin_test ModelSkinTestEntryPoint model_skin_test.c
        PRECISE_FP LIBRARIES laiue_model laiue::media_support TEST laiue.model.skin)
    laiue_add_harness(laiue_model_skin_alias_test ModelSkinAliasTestEntryPoint
        model_skin_alias_test.c PRECISE_FP LIBRARIES laiue::media_support
        TEST laiue.model.skin_alias)
endif()
if(TARGET laiue_animation)
    laiue_add_harness(laiue_animation_test AnimationTestEntryPoint animation_test.c
        LIBRARIES laiue_animation laiue::media_support TEST laiue.animation.sampling)
    laiue_add_harness(laiue_animation_scratch_test AnimationScratchTestEntryPoint
        animation_scratch_test.c PRECISE_FP LIBRARIES laiue_animation
        TEST laiue.animation.scratch)
    if(TARGET laiue_content AND laiue_shared_modules)
        laiue_add_harness(laiue_animation_pack_test AnimationPackTestEntryPoint
            animation_pack_test.c BOOTSTRAP
            LIBRARIES laiue_animation laiue_content laiue::media_support
            DEPENDS laiue_content TEST laiue.animation.packs)
    endif()
endif()
if(TARGET laiue_animation_demo AND TARGET laiue_animation AND TARGET laiue_model)
    add_test(NAME laiue.animation.demo_cpu COMMAND laiue_animation_demo)
    set_tests_properties(laiue.animation.demo_cpu PROPERTIES TIMEOUT 30
        ENVIRONMENT "LAIUE_ANIMATION_DEMO_MODE=cpu;LAIUE_ANIMATION_REQUIRE_FULL=1")
    laiue_add_harness(laiue_animation_model_test AnimationModelTestEntryPoint
        animation_model_test.c PRECISE_FP
        LIBRARIES laiue_animation laiue_model laiue::math_support
        DEPENDS laiue_animation_demo_assets TEST laiue.animation.model_binding)
    foreach(backend IN ITEMS vulkan d3d12)
        if(backend STREQUAL "vulkan" AND LAIUE_RENDER_HAS_VULKAN_TARGET)
            set(require_driver "${LAIUE_REQUIRE_VULKAN_TEST_DRIVER}")
        elseif(backend STREQUAL "d3d12" AND WIN32 AND LAIUE_RENDER_HAS_D3D12)
            set(require_driver "${LAIUE_REQUIRE_D3D12_TEST_DRIVER}")
        else()
            continue()
        endif()
        set(demo_test "laiue.animation.demo_${backend}")
        add_test(NAME ${demo_test} COMMAND laiue_animation_demo)
        set_tests_properties(${demo_test} PROPERTIES TIMEOUT 90
            ENVIRONMENT "LAIUE_ANIMATION_DEMO_MODE=capture;LAIUE_ANIMATION_REQUIRE_FULL=1;LAIUE_ANIMATION_DEMO_BACKEND=${backend};LAIUE_ANIMATION_REQUIRE_DRIVER=$<BOOL:${require_driver}>")
        # The demo enforces the driver requirement itself and reports 125 otherwise.
        laiue_set_gpu_test_properties(OFF ${demo_test})
        if(backend STREQUAL "vulkan")
            laiue_add_vulkan_validation(${demo_test})
        endif()
    endforeach()
endif()

# Infinite world of models.
if(TARGET laiue_mesh_world)
    laiue_add_harness(laiue_mesh_world_test MeshWorldTestEntryPoint mesh_world_test.c
        BOOTSTRAP LIBRARIES laiue_mesh_world TEST laiue.mesh_world.queries)
endif()
if(TARGET laiue_mesh_world_render AND TARGET laiue_mesh_world)
    laiue_add_harness(laiue_mesh_world_render_test MeshWorldRenderTestEntryPoint
        mesh_world_render_test.c LIBRARIES laiue_mesh_world_render laiue_mesh_world
        TEST laiue.mesh_world.render)
    # The same implementation compiled with a test allocator; production keeps
    # the ordinary platform ABI.
    configure_file("${laiue_src}/graphics/mesh_world_render/mesh_world_render.c"
        "${CMAKE_CURRENT_BINARY_DIR}/mesh_world_render_failure_subject.c" COPYONLY)
    add_library(laiue_mesh_world_render_failure_subject OBJECT
        "${CMAKE_CURRENT_BINARY_DIR}/mesh_world_render_failure_subject.c")
    target_link_libraries(laiue_mesh_world_render_failure_subject PRIVATE
        laiue_common laiue::math_support)
    target_compile_definitions(laiue_mesh_world_render_failure_subject PRIVATE
        LAIUE_STATIC=1 PlatformAllocate=RendererTestAllocate
        PlatformReallocate=RendererTestReallocate PlatformFree=RendererTestFree)
    laiue_add_harness(laiue_mesh_world_render_failure_test MeshWorldRenderFailureTestEntryPoint
        mesh_world_render_failure_test.c
        $<TARGET_OBJECTS:laiue_mesh_world_render_failure_subject>
        STATIC LIBRARIES laiue_mesh_world laiue::math_support
        TEST laiue.mesh_world.render_failure)
endif()
if(TARGET laiue_mesh_world_demo_common AND TARGET laiue_mesh_world)
    laiue_add_harness(laiue_mesh_world_demo_world_test MeshWorldDemoWorldTestEntryPoint
        mesh_world_demo_world_test.c BOOTSTRAP
        LIBRARIES laiue_mesh_world_demo_common laiue_mesh_world
        TEST laiue.mesh_world.demo_world)
endif()
if(TARGET laiue_mesh_world_demo AND TARGET laiue_model AND TARGET laiue_content
   AND TARGET laiue_mesh_world AND TARGET laiue_mesh_world_render)
    add_test(NAME laiue.mesh_world.demo_headless COMMAND laiue_mesh_world_demo --headless 12)
    set_tests_properties(laiue.mesh_world.demo_headless PROPERTIES TIMEOUT 60)
endif()

# Walk example.
laiue_add_harness(laiue_walk_simulation_test WalkSimulationTestEntryPoint
    walk_simulation_test.c "${laiue_walk_example}/walk_simulation.c"
    LIBRARIES laiue::platform_support INCLUDES "${laiue_walk_example}"
    TEST laiue.example.walk_simulation TIMEOUT 30)
laiue_add_harness(laiue_walk_runtime_test WalkRuntimeTestEntryPoint walk_runtime_test.c
    LIBRARIES laiue_walk_common INCLUDES "${laiue_src}" "${laiue_walk_example}"
    TEST laiue.example.walk_runtime)
laiue_add_harness(laiue_walk_gameplay_test WalkGameplayTestEntryPoint walk_gameplay_test.c
    LIBRARIES laiue_walk_common laiue::physics laiue::numeric
    INCLUDES "${laiue_walk_example}" TEST laiue.example.walk_gameplay)
laiue_add_harness(laiue_walk_scenario_test WalkScenarioTestEntryPoint walk_scenario_test.c
    LIBRARIES laiue_walk_scenario_support INCLUDES "${laiue_walk_example}"
    TEST laiue.example.walk_scenario)
laiue_add_harness(laiue_walk_world_test WalkWorldTestEntryPoint walk_world_test.c
    LIBRARIES laiue_walk_common laiue::math_support INCLUDES "${laiue_walk_example}"
    TEST laiue.example.walk_world)
if(TARGET laiue_media_support)
    laiue_add_harness(laiue_walk_visuals_test WalkVisualsTestEntryPoint walk_visuals_test.c
        LIBRARIES laiue_walk_common laiue::physics laiue::numeric laiue::math_support
            laiue::media_support
        INCLUDES "${laiue_walk_example}" TEST laiue.example.walk_visuals)
endif()
if(TARGET laiue_frame_check)
    add_test(NAME laiue.tools.frame_check
        COMMAND laiue_frame_check "${PROJECT_SOURCE_DIR}/examples/walk/android/assets/textures/grass.png")
    add_test(NAME laiue.tools.frame_check.reject_text
        COMMAND laiue_frame_check "${PROJECT_SOURCE_DIR}/README.md")
    set_tests_properties(laiue.tools.frame_check.reject_text PROPERTIES WILL_FAIL TRUE)
endif()

find_package(Python3 3.9 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME laiue.tools.check_versions
        COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/check_versions_test.py")
    add_test(NAME laiue.tools.check_ci_graph
        COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/check_ci_graph_test.py")
endif()

# ASan/UBSan slow compute-heavy tests several times over; scale the limits so
# a timeout still means a hang rather than instrumentation overhead.
if(LAIUE_ENABLE_SANITIZERS OR LAIUE_BUILD_FUZZERS)
    get_property(laiue_sanitized_tests DIRECTORY PROPERTY TESTS)
    foreach(sanitized_test IN LISTS laiue_sanitized_tests)
        get_test_property(${sanitized_test} TIMEOUT sanitized_timeout)
        if(sanitized_timeout)
            math(EXPR sanitized_timeout "${sanitized_timeout} * 4")
            set_tests_properties(${sanitized_test} PROPERTIES TIMEOUT ${sanitized_timeout})
        endif()
    endforeach()
endif()
