# Contributing to laiue

[Report a bug](https://github.com/landiunload/laiue/issues/new/choose) with a
small reproducer and the SDK version or commit. For design questions, start
a [discussion](https://github.com/landiunload/laiue/discussions).
[Report security issues privately](SECURITY.md).

## Build and test

Use CMake 4.2+, Ninja and a C17 compiler. From the repository root in
Visual Studio Developer PowerShell, run the following commands.

```powershell
cmake --preset windows-msvc
cmake --build --preset windows-msvc-release --parallel
ctest --preset windows-msvc-release --parallel --output-on-failure
```

For the Linux core, replace `windows-msvc` with `linux-gcc`. Repeat with
`-debug` in place of `-release`. See the [development guide](docs/development.md)
for toolchains, presets and platform checks.

## Before opening a pull request

- Keep the change focused. Preserve the C ABI, data formats and optional
  dependencies. Add a regression test and update the nearest guide.
- Run the relevant test first, then both suites. For optimizations, include
  repeatable before and after results on typical and difficult inputs.
- Format touched C files and headers with `clang-format`. Fix compiler and
  `clang-tidy` diagnostics. Run `pwsh -NoProfile -File tools/check_architecture.ps1`
  and `git diff --check`.

CI must pass before squash merge into `main`. Use a descriptive PR title
for the commit. Omit sign-offs, generated-by lines and session links.
`Co-authored-by` is allowed for `rossia7612-arch` and `landiunload`.

## Releases

Follow [SemVer](https://semver.org). Update `CMakeLists.txt` and
[CHANGELOG.md](CHANGELOG.md) in a pull request. Push an annotated
`vX.Y.Z` tag on the merged commit to publish the SDKs. Reserve tags for releases.
