# Route

Tap or click a free tile to move the flag. The cyan dashes show the A*
grid path. The dot follows the gold line. **Quick** smooths the grid path.
**Shortest** lets a point turn at any visible cell centre. **Corners** lets
a square half a cell wide turn between centres. **Reset** restores the
original flag and Quick mode.

![The Corners route on Android with a moving cyan dot](android.png)

Captured on Android 15 with software Vulkan at 2400 × 1080. The terrain,
trees and route are coloured triangles. The [terminal example](../../sdk/route)
and this scene use [the same grid and solver](../../sdk/route/route.h).
The map stays on the GPU between taps. Once the dot arrives the window
waits for input or a redraw.

## Which route is shortest?

A* minimises grid cost. On this map each straight step costs 1,000 and
each diagonal costs 1,414. The original flag costs 41,038. Quick skips
visible intermediate cells, taking 39.35 cells through 10 points. Shortest
takes 38.30 through 11 points. It builds a tree on first use and reuses it
for every flag.

Corners takes 38.08 cells through 10 points. The centre of the square
stays at least a quarter cell from the walls. Restricting that same
square to turns at cell centres would require 39.80 cells. The point
in Shortest can pass closer to walls, so it can win on other maps.

The [console demo](../../sdk/route) prints both sets of waypoints with
`find_route --shortest` and `find_route --corners`.

## Android

Use the Android SDK, NDK and JDK from the [build guide](../../docs/development.md).
Set `ANDROID_NDK_HOME` and `ANDROID_HOME`. From the repository root, point
CMake to a development keystore compatible with [the APK packager](../../cmake/LaiueAndroid.cmake).

```sh
cmake --preset android-arm64-shared -DLAIUE_ANDROID_KEYSTORE=/path/to/debug.keystore
cmake --build --preset android-arm64-shared-release --target laiue_route_apk
adb install -r build/android-arm64-shared/android/laiue_route_apk.apk
```

Open **laiue Route** in landscape. The phone needs ARM64, Android 9 or later
and Vulkan 1.2. For an x86-64 emulator replace `arm64` with `x86_64` in
both presets and the APK path.

## Desktop

From a Visual Studio Developer PowerShell, run

```powershell
cmake --preset windows-msvc -DLAIUE_BUILD_EXAMPLES=ON
cmake --build --preset windows-msvc-release --target laiue_route
./build/windows-msvc/bin/Release/laiue_route.exe
```

The example needs shared window, input, graphics and navigation modules.
The captions use the optional UI module. If it is absent the map remains
interactive.
