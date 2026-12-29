#pragma once

// Макросы экспорта/импорта: внутри своей DLL/.so символы экспортируются,
// для всех остальных модулей — импортируются. На ELF сборка использует
// hidden visibility и открывает только публичный ABI.

#if defined(LAIUE_STATIC)
#define LAIUE_EXPORT
#define LAIUE_IMPORT
#elif defined(_WIN32)
#define LAIUE_EXPORT __declspec(dllexport)
#define LAIUE_IMPORT __declspec(dllimport)
#else
#define LAIUE_EXPORT __attribute__((visibility("default")))
#define LAIUE_IMPORT __attribute__((visibility("default")))
#endif

#if defined(LAIUE_BUILD_WINDOW)
#define LAIUE_WINDOW_API LAIUE_EXPORT
#else
#define LAIUE_WINDOW_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_INPUT)
#define LAIUE_INPUT_API LAIUE_EXPORT
#else
#define LAIUE_INPUT_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_AUDIO) || defined(LAIUE_BUILD_AUDIO_PACK)
#define LAIUE_AUDIO_API LAIUE_EXPORT
#else
#define LAIUE_AUDIO_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_SCENE)
#define LAIUE_SCENE_API LAIUE_EXPORT
#else
#define LAIUE_SCENE_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_VOXEL_RENDER)
#define LAIUE_VOXEL_RENDER_API LAIUE_EXPORT
#else
#define LAIUE_VOXEL_RENDER_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_SCENE_MATH)
#define LAIUE_SCENE_MATH_API LAIUE_EXPORT
#else
#define LAIUE_SCENE_MATH_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_VOXEL_RAYCAST)
#define LAIUE_VOXEL_RAYCAST_API LAIUE_EXPORT
#else
#define LAIUE_VOXEL_RAYCAST_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_UI)
#define LAIUE_UI_API LAIUE_EXPORT
#else
#define LAIUE_UI_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_NUMERIC)
#define LAIUE_NUMERIC_API LAIUE_EXPORT
#else
#define LAIUE_NUMERIC_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_WORLD)
#define LAIUE_WORLD_API LAIUE_EXPORT
#else
#define LAIUE_WORLD_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_MESHER)
#define LAIUE_MESHER_API LAIUE_EXPORT
#else
#define LAIUE_MESHER_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_RENDER)
#define LAIUE_RENDER_API LAIUE_EXPORT
#else
#define LAIUE_RENDER_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_PHYSICS)
#define LAIUE_PHYSICS_API LAIUE_EXPORT
#else
#define LAIUE_PHYSICS_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_TASK)
#define LAIUE_TASK_API LAIUE_EXPORT
#else
#define LAIUE_TASK_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_CONTENT)
#define LAIUE_CONTENT_API LAIUE_EXPORT
#else
#define LAIUE_CONTENT_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_MOD)
#define LAIUE_MOD_API LAIUE_EXPORT
#else
#define LAIUE_MOD_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_MODEL)
#define LAIUE_MODEL_API LAIUE_EXPORT
#else
#define LAIUE_MODEL_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_ANIMATION)
#define LAIUE_ANIMATION_API LAIUE_EXPORT
#else
#define LAIUE_ANIMATION_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_MESH_WORLD)
#define LAIUE_MESH_WORLD_API LAIUE_EXPORT
#else
#define LAIUE_MESH_WORLD_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_MESH_WORLD_RENDER)
#define LAIUE_MESH_WORLD_RENDER_API LAIUE_EXPORT
#else
#define LAIUE_MESH_WORLD_RENDER_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_LATENCY)
#define LAIUE_LATENCY_API LAIUE_EXPORT
#else
#define LAIUE_LATENCY_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_JOURNAL)
#define LAIUE_JOURNAL_API LAIUE_EXPORT
#else
#define LAIUE_JOURNAL_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_KV)
#define LAIUE_KV_API LAIUE_EXPORT
#else
#define LAIUE_KV_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_AUTH)
#define LAIUE_AUTH_API LAIUE_EXPORT
#else
#define LAIUE_AUTH_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_HTTP)
#define LAIUE_HTTP_API LAIUE_EXPORT
#else
#define LAIUE_HTTP_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_PERSIST)
#define LAIUE_PERSIST_API LAIUE_EXPORT
#else
#define LAIUE_PERSIST_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_NAVIGATION)
#define LAIUE_NAVIGATION_API LAIUE_EXPORT
#else
#define LAIUE_NAVIGATION_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_NET)
#define LAIUE_NET_API LAIUE_EXPORT
#else
#define LAIUE_NET_API LAIUE_IMPORT
#endif

#if defined(LAIUE_BUILD_FRAME_MONITOR)
#define LAIUE_FRAME_MONITOR_API LAIUE_EXPORT
#else
#define LAIUE_FRAME_MONITOR_API LAIUE_IMPORT
#endif
