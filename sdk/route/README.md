# Route

Run a deterministic A* search on a 35 × 13 map. The program prints a plain
text map in your terminal. It loads just the `navigation` module.

[![The blue dashed route follows grid cells. The gold segments connect the remaining waypoints.](../../docs/images/route.svg)](route.h)

The [interactive version](https://github.com/landiunload/laiue/tree/main/examples/route) uses the same map and solver. Tap a tile to change the destination.

## Run

Unpack the [desktop SDK](https://github.com/landiunload/laiue/releases/latest)
and point CMake at the directory containing `include` and `lib`. Use CMake 4.2+,
Ninja and a C17 compiler for the same architecture. On Windows, open Developer
PowerShell. Run these commands from this folder.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="/path/to/sdk"
cmake --build build
./build/find_route
ctest --test-dir build --output-on-failure
```

The sample prints `A*  35 cells  ->  10 waypoints`. A star marks a step on
the original route. Each `o` marks an intermediate waypoint. The illustration
plots both paths on the same grid, with trees and rocks on blocked cells.

## Shortest across visible cells

With [a current source build](../../docs/development.md) installed, run
`./build/find_route --shortest`. This finds a path of **38.30 cells through
11 points**, compared with 39.35 through 10 after quick smoothing. The
extra turn saves distance.

The [sight tree](../../docs/navigation.md) connects visible cell centres.
Build it once per start and map, then trace parents from any goal. Nonzero
terrain costs are treated alike. Use the regular search for weighted maps.
SDK 0.3.0 predates this option and still runs the regular example.

## Turn between cell centres

Run `./build/find_route --corners` with a current SDK. A square half a cell
wide takes a 38.08-cell route through 10 points. The same square restricted
to turns at cell centres needs 39.80 cells. The older `--shortest` mode
models a point and can pass too close to a wall for this square.

Both commands print coordinates relative to the centre of the first cell.
The [corner search](../../docs/navigation.md) returns coordinates from
the map boundary in units of 1/256 cell. The example uses a fixed half-width
of 64 units and converts the output for display.

## Try a different route

In [route.h](route.h), replace a `#` wall with a `.` floor tile and rebuild.
Keep one start (`S`), one goal (`G`) and the same row lengths. The test
checks the original map, so its counts may change with your edits.

`gridFindPath` writes into an array owned by the caller. `gridSmoothPath`
reuses that array and returns its new length. It rejects shortcuts across
walls and closed diagonal corners. Keep the module beside the executable
when copying it to another folder.
