laiue_add_module(navigation
    RUNTIME_ROLE CORE
    SOURCES
        navigation.h
        navigation_service.h
        nav_internal.h
        nav_query.c
        nav_graph.c
        nav_grid.c
        nav_clearance.c
        module_entry.c
        ../../api.h
)
