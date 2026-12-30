[![laiue — a modular C17 engine. See the runnable pathfinding example.](docs/images/route.svg)](sdk/route/README.md)

<p align="center">
  <strong>Build games and native apps in C17. Keep your own main loop.</strong>
</p>

<p align="center">
  <a href="https://github.com/landiunload/laiue/releases/latest"><strong>Download SDK</strong></a> ·
  <a href="docs/README.md">Documentation</a> ·
  <a href="https://github.com/landiunload/laiue/discussions">Discussions</a> ·
  <a href="https://github.com/landiunload/laiue/blob/main/CONTRIBUTING.md">Contribute</a>
</p>

<p align="center">
  <a href="https://github.com/landiunload/laiue/actions/workflows/build.yml"><img src="https://github.com/landiunload/laiue/actions/workflows/build.yml/badge.svg?branch=main" alt="Build and tests"></a>
  <a href="https://github.com/landiunload/laiue/releases/latest"><img src="https://img.shields.io/github/v/release/landiunload/laiue" alt="Latest release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue" alt="MIT license"></a>
</p>

**laiue** gives each module a versioned C interface. A command-line tool can
ship with just decimal arithmetic. A game can add streaming worlds, navigation,
audio and a D3D12 or Vulkan renderer. You choose which modules to load and how
to handle a missing service.

## Run the map above

[Download the SDK](https://github.com/landiunload/laiue/releases/latest) for Windows,
Linux or macOS and unpack it. Start in `share/laiue` if it contains
`sdk/route`. For v0.3.0, use the root of the unpacked
[source tree](https://github.com/landiunload/laiue/archive/refs/heads/main.zip).
Use a C17 compiler, CMake 4.2+ and Ninja. On Windows, open Developer PowerShell.
Replace `/path/to/sdk` with the directory containing `include` and `lib`.

```sh
cmake -S sdk/route -B build/route -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="/path/to/sdk"
cmake --build build/route
./build/route/find_route
```

The [console demo](sdk/route/main.c) finds a path through **35 cells** and
smooths it to **10 waypoints**. The blue dashes and gold line above show
both results. Move a wall in [the grid](sdk/route/route.h) and rebuild, or
[tap to move the flag](https://github.com/landiunload/laiue/tree/main/examples/route)
in the interactive version for Android and desktop.

## Pick a starting point

| Project | What to try |
| --- | --- |
| [Receipt](sdk/receipt/README.md) | Add decimal prices exactly and reject overflow with just `numeric`. |
| [Checkpoint](sdk/store/README.md) | Save a room and a score together, reject a stale update and restore both values. |
| [Mesh world](https://github.com/landiunload/laiue/tree/main/examples/mesh_world) | Walk through a streamed forest or run it headless. |
| [Image viewer](https://github.com/landiunload/laiue/tree/main/examples/viewer) | Share one viewer across Windows, Linux and Android. |
| [Live code](sdk/live_module/README.md) | Rebuild native logic between ticks with a development build of the SDK. |

To add the [receipt example](sdk/receipt/main.c) to a CMake project, select
just one module. The SDK puts its shared library beside the executable.

```cmake
find_package(laiue CONFIG REQUIRED)
add_executable(receipt main.c)
laiue_use_modules(receipt numeric)
```

[Build from source](https://github.com/landiunload/laiue/blob/main/CONTRIBUTING.md) ·
[Platform support](docs/portability.md) · [Module dependencies](docs/module_architecture.md) ·
[MIT license](LICENSE)
