# laiue documentation

Try [Route](../sdk/route/README.md) for pathfinding, [Receipt](../sdk/receipt/README.md)
for decimal arithmetic or [Checkpoint](../sdk/store/README.md) for durable saves.
Each is a standalone C17 project for the [desktop SDK](https://github.com/landiunload/laiue/releases/latest).
The examples are in English. The detailed guides below are in Russian.

## Choose a module

| If you want to… | Read |
| --- | --- |
| Load one service and handle missing modules | [Application SDK](applications.md) · [Dependencies and ABI](module_architecture.md) |
| Save state or keep a local database | [Save files](persist.md) · [Journal](journal.md) · [Key-value store](kv.md) |
| Connect an app or a game | [Loopback HTTP](http.md) · [JSON input](applications.md#чтение-json) and [output](applications.md#запись-json) · [Datagram transport](net.md) |
| Build a world with models or voxels | [Mesh worlds](mesh_world.md) · [Streaming demo](mesh_world_demo.md) · [Voxel sandbox](walk_gameplay.md) |
| Move agents or simulate bodies | [Navigation](navigation.md) · [Character physics](physics.md) · [Rigid bodies](rigid_physics.md) |
| Load and display assets | [Content formats](content_formats.md) · [Geometry](graphics_geometry.md) · [Animation](animationpacks.md) · [Audio](audio.md) |
| Extend or profile the engine | [Native modules](modding.md) · [Live code](../sdk/live_module/README.md) · [Diagnostics](diagnostics.md) |

For interactive examples, [explore a voxel world](https://github.com/landiunload/laiue/tree/main/examples/walk)
or [play a skeletal animation](https://github.com/landiunload/laiue/tree/main/examples/animation).

## Deployment

The desktop SDK stages the shared libraries selected by `laiue_use_modules`
beside each executable. Ship them together. Check the [platform matrix](portability.md)
before choosing a renderer. The Linux release SDK is headless. For a Vulkan
window on X11, build the [mesh world demo](mesh_world_demo.md) from source.

Direct calls run in the application's process. Use the
[isolated profile](applications.md) for supported work that needs its own
process. A native crash inside the application can terminate the host.

[Architecture](architecture.md) · [Build and test](development.md) ·
[Ask a question](https://github.com/landiunload/laiue/discussions)
