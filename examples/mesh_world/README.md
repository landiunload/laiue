# Mesh world

![A streamed forest of low-poly trees](../../docs/images/mesh-world.png)

Walk through a forest streamed from a model pack. The demo loads nearby
cells and converts their positions to camera-relative coordinates for rendering.

Build from the repository root with CMake 4.2+ and Ninja.

### Windows

Use x64 Developer PowerShell.

```powershell
cmake --preset windows-msvc -DLAIUE_BUILD_EXAMPLES=ON
cmake --build --preset windows-msvc-release --target laiue_mesh_world_demo
./build/windows-msvc/bin/Release/laiue_mesh_world_demo.exe
```

### Linux

Use the Vulkan and X11 preset on x86_64.

```sh
cmake --preset linux-vulkan-x11-walk
cmake --build --preset linux-vulkan-x11-walk-release --target laiue_mesh_world_demo
./build/linux-vulkan-x11-walk/bin/Release/laiue_mesh_world_demo
```

Append `--headless 12` to run twelve frames without a window.
See the [Russian guide](../../docs/mesh_world_demo.md) for controls,
validation and the asset pack layout.
