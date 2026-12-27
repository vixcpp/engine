# Vix Engine

Vix Engine is the reusable execution foundation behind Vix build-like
workflows. It owns data models and parsing logic that are not specific to the
command-line interface.

The CLI remains responsible for command parsing, terminal output, progress
rendering, colors, Cloud reporting, and command dispatch. The dependency
direction is one-way:

```text
modules/cli
  -> modules/engine
```

`modules/engine` must not depend on `modules/cli`.

## Current Scope

The repository provides two independently linkable libraries:

- the `vix::engine` CMake target;
- the `vix::diagnostics` CMake target for analyzing existing compiler,
  linker, build, and runtime evidence without executing a process;
- the `<vix/engine.hpp>` umbrella header;
- minimal public execution boundary types;
- build node and build task models;
- `compile_commands.json` parsing;
- GCC/Clang dependency-file parsing.

Diagnostics has no dependency on Engine, the CLI, a Registry, or a network
service. Source remapping is explicit and does not read the named files.
Terminal rendering, command dispatch, and Registry integration remain in the
CLI. Engine retains process execution, scheduling, and caches.

An installed consumer can use Diagnostics alone:

```sh
cmake -S . -B build-diagnostics -DVIX_ENGINE_DIAGNOSTICS_ONLY=ON -DVIX_ENGINE_FETCH_JSON=OFF
cmake --build build-diagnostics --target vix_diagnostics
```

```cmake
find_package(vix_diagnostics CONFIG REQUIRED)
target_link_libraries(my_tool PRIVATE vix::diagnostics)
```

```cpp
#include <vix/diagnostics/Diagnostics.hpp>

auto analysis = vix::diagnostics::analyze_compiler_output(existing_log);
for (const auto& finding : analysis.batch.findings) {
  // Consume finding.code, finding.title, and reported locations.
}
```

The caller supplies corroborated sanitizer reports when available. Arbitrary
program output alone does not establish a sanitizer finding. Catalog codes
remain provisional where their entries say so.
Returned diagnostics own their messages and locations. Evidence offsets refer
to caller-supplied input; keep that input if later evidence inspection is
needed.

`vix::engine::Diagnostic` and `DiagnosticSeverity` alias the Diagnostics model.
Clients of earlier Engine headers must replace `message` with `title`, use the
optional `primary` location instead of `file`/`line`/`column`, and use the
`error`, `warning`, and `note` severity values. Unknown locations remain absent.
The shared model defaults to error severity; informational messages must select
`note` explicitly. The former Engine record is not source or ABI compatible
with this model, and no binary compatibility is claimed across this change.

## Standalone Build

From this directory:

```bash
cmake -S . -B build-ninja -G Ninja -DVIX_ENGINE_BUILD_TESTS=ON
cmake --build build-ninja
ctest --test-dir build-ninja --output-on-failure
```

When built inside the main Vix repository, the umbrella build provides
`vix::json` before adding `vix::engine`.
