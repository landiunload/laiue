# Receipt

Add item prices from the command line. The `numeric` module parses each price
as an exact number of cents. The program checks for overflow before adding it.

## Run

Use the desktop SDK from v0.3.0 or a local build of laiue, a C17 compiler,
CMake 4.2+ and Ninja. On Windows, open Developer PowerShell. From this folder,
replace `/path/to/sdk` with the extracted or installed SDK directory.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="/path/to/sdk"
cmake --build build
./build/receipt 12 0.10 0.2
ctest --test-dir build --output-on-failure
```

```text
Total 12.30
```

Use unsigned prices with up to two digits after the decimal point.
The maximum total is `92233720368547758.07`. Invalid input or overflow
returns exit code 2 and prints no partial total.

Keep the numeric library beside the executable when moving it.
`laiue_use_modules(receipt numeric)` puts it there at build time.
If the service cannot load, the program prints a diagnostic and exits with code 1.
