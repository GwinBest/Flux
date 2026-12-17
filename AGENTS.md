# Agent Instructions

## Project Overview

Flux is a C++23 networking library with HTTP protocol and server components. The project is built with CMake.

## Repository Layout

- `Source/` contains the library implementation, organized into networking, protocol, server, and utility components.
- `Test/` contains the GoogleTest test suite, arranged to match the corresponding source areas.
- `Demo/` contains the optional demo executable.
- `Build/` is used for generated build files; do not edit generated files there.

## Build and Test

Use the CMake `debug` preset for a build that includes the demo and tests:

```text
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

The project requires CMake 3.29 or newer and a C++23-capable compiler. CMake may download Boost, spdlog, and GoogleTest
with `FetchContent` when suitable installed packages are not found.

## Change Guidelines

- Keep changes focused and follow existing project patterns and C++23 conventions.
- Follow `.clang-format` for formatting and `.clang-tidy` for static-analysis expectations; avoid unrelated
  reformatting.
- Always run `clang-tidy` after making code changes and fix all reported issues before considering the work complete.
- Add or update tests under `Test/` when changing library behavior, and run the relevant tests when practical.
- Tests must provide full behavioral coverage for every affected class: cover every method, branch, and supported
  behavior, including all values in finite input domains and boundary cases such as minimum, maximum, zero, and
  one. For unbounded or continuous domains, cover each meaningful equivalence class and its boundaries rather than
  attempting an impossible enumeration of every value.
- Preserve the existing CMake presets and options when changing build configuration.
