# Checkpoint

Save a room and a score in one transaction. The program rejects a stale
update, closes the file, then opens it again to verify both values and
their versions. It loads only the `journal` and `kv` modules.

## Run

Use the [desktop SDK](https://github.com/landiunload/laiue/releases/latest)
0.3.0 or later, a C17 compiler, CMake 4.2+ and Ninja. On Windows, open
Developer PowerShell. From this folder, replace `/path/to/sdk` with the
directory containing `include` and `lib`.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="/path/to/sdk"
cmake --build build
./build/checkpoint build/slot-1.kv
ctest --test-dir build --output-on-failure
```

```text
Stale update rejected.
Restored checkpoint 1 in Atrium with score 2400.
```

The program keeps the file. Choose a new path for each run. Reusing an
existing path returns exit code 2 and leaves the file untouched. CTest
uses its own temporary file and checks that a second run cannot replace it.

## How it works

An empty store starts at commit 0. The first commit gives both keys
version 1. The next writer expects commit 0, so its score change fails.
Reopening with a minimum commit of 1 rejects an older, empty store.
See [main.c](main.c) for the complete example.
