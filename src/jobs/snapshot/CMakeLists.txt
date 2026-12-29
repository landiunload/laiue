laiue_add_module(snapshot
    RUNTIME_ROLE CORE
    SOURCES snapshot.h snapshot_service.h snapshot.c module_entry.c ../../api.h)
if(NOT LAIUE_PLATFORM_EXTERNAL OR LAIUE_ADAPTER_NATIVE_ATOMICS)
    target_compile_definitions(laiue_snapshot PRIVATE LAIUE_NATIVE_ATOMICS=1)
endif()
