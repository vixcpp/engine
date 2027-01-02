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

The source tree also declares native targets in `vix.toml`. In Vix's local
workspace, `engine::diagnostics` builds Diagnostics independently, while
`engine::engine` consumes the declared Env, Path and JSON providers. The native
`bootstrap-runtime` archive owns the existing process, bounded bootstrap plan,
content hash and machine-inspection implementation shared by Engine and the
minimal launcher. It does not link Diagnostics, JSON or the native planner.
The native Env provider separates OS-native environment access into its own
archive, so this launcher closure does not build the rest of Env or Path.
Consumers of the complete native Engine target receive these archive
dependencies through the same target graph. Native manifests are the internal
build authority. External CMake entrypoints are generated during source-package
preparation; these declarations do not publish a Registry package.

## Current Scope

The repository provides two independently linkable libraries:

- the `vix::engine` CMake target;
- the `vix::diagnostics` CMake target for analyzing existing compiler,
  linker, build, and runtime evidence without executing a process;
- the `<vix/engine.hpp>` umbrella header;
- native manifest loading, project constraints, target resolution and build contexts;
- native planning, scheduling, object caching and transactional artifact publication;
- public execution and local project construction requests;
- build node and build task models;
- `compile_commands.json` parsing;
- GCC/Clang dependency-file parsing.

Native tooling can request `NativeBuildControls::retainCompileCommands` and
read `NativeBuildPlan::compileCommands`, including units reused from cache.
`native_compilation_database` projects those backend-generated logical argument
vectors to a bounded compilation database. This metadata neither schedules
additional work nor describes a hermetic inherited tool environment. The
internal Seed frontend can publish it outside its source tree with
`--compilation-database`, using the existing transactional data publisher.

Diagnostics has no dependency on Engine, the CLI, a Registry, or a network
service. Source remapping is explicit and does not read the named files.
Terminal rendering, command dispatch, and Registry integration remain in the
CLI. Engine retains process execution, scheduling, and caches.

An external consumer can build a prepared Diagnostics source package alone:

```sh
cmake -S /absolute/path/to/prepared/diagnostics -B build-diagnostics \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/absolute/path/to/diagnostics-prefix
cmake --build build-diagnostics --parallel 2
cmake --install build-diagnostics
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

Compiler evidence references retain byte ranges in the original supplied output,
before ANSI removal or include/template context formatting. Their offsets do not
refer to synthesized presentation text. A diagnostic line cut by the input limit
has incomplete evidence; a matching fragment cannot certify a compile-fail check.

`vix::engine::Diagnostic` and `DiagnosticSeverity` alias the Diagnostics model.
Clients of earlier Engine headers must replace `message` with `title`, use the
optional `primary` location instead of `file`/`line`/`column`, and use the
`error`, `warning`, and `note` severity values. Unknown locations remain absent.
The shared model defaults to error severity; informational messages must select
`note` explicitly. The former Engine record is not source or ABI compatible
with this model, and no binary compatibility is claimed across this change.

## Standalone Build

Within the Vix integration workspace, use its native targets:

```bash
vix build engine::engine --backend native -d /absolute/path/to/vix
vix build engine::diagnostics --backend native -d /absolute/path/to/vix
vix test engine:: --backend native -d /absolute/path/to/vix --fail-fast
```

The integration workspace declares the Env, Path, Error and JSON providers.
Building from a prepared source distribution without an installed Vix uses its
system-toolchain bootstrap entrypoint and Seed. Independent Engine source
packages require the Env foundation (and its Error and Path dependencies), JSON
and Diagnostics. Install their generated CMake packages into a prefix before
configuring Engine with that `CMAKE_PREFIX_PATH`. Diagnostics-only consumption
does not configure those Engine dependencies. The source-package preparation
contract below describes the boundary and provisional package versions.

## Native Local Builds

An Engine consumer can load and build a local `vix.toml` directly:

```cpp
#include <vix/engine/Engine.hpp>

int main()
{
    vix::engine::NativeBuildRequest request;
    request.projectRoot = ".";
    request.profile = "release";
    const auto result = vix::engine::Engine{}.build(request);
    return result.success() ? 0 : result.execution.exitCode;
}
```

Link the application to `vix::engine`. This API requires neither a CLI binary
nor a Registry connection. The GNU/Linux backend supports C++20 and C++23,
and format-2 C99, C11 and C17 projects. Its default uses GCC or Clang targeting
the Linux host; explicit cross builds are described below. Native backend
admission uses the observed compiler dialect, target, SDK and runtime evidence.
GNU-compatible Darwin, Windows/MSVC, Android NDK and WASI paths have distinct
command, artifact and capability checks. Unsupported combinations fail explicitly;
backend implementation does not imply qualification on the corresponding OS.

Dependent build orchestration can set
`request.controls.retainInputSnapshots = true` to obtain owned
`result.verifiedInputSnapshots` after successful publication. These observations
include compiler-discovered inputs, published outputs, configuration, tools and
complete generated output sets. Revalidate each snapshot with
`native::native_input_snapshot_matches(snapshot, diagnostic)` before using its
artifacts in a dependent operation. They are operation-local evidence, not a
persistent artifact certificate or a substitute for provider integrity checks.
The default retains no additional snapshots and uses the same build identities.

Retained producer plans also record the selected MSVC CRT in
`plan.compileRequirements` and known command-line libstdc++ ABI settings in
`plan.libstdcxxAbiRequirements`, including cache-only plans. Empty ABI entries
mean unknown or inconsistent settings; they must not certify a library export.
These facts account for controlled compiler options relative to the observed
compiler default. They do not interpret source-level macro changes or prove
universal C++ ABI compatibility.

`native_compile_usage_arguments` in `NativeCompileUsage.hpp` converts explicit
scalar compile requirements through the same implementation used by native
commands. It returns owned position-dependent and subsequent arguments for a
known compiler dialect and language, without selecting a profile or toolchain,
reading files or executing processes. It also validates unsupported requirements;
C++-only options are omitted for C sources. Callers still own visibility,
capability admission and the rest of the build context.

Format-2 `uses` also accepts an ordered array when link requirements interleave
visibilities or repeat an archive:

```toml
uses = [
  { target = "first", visibility = "public" },
  { target = "second", visibility = "private" },
  { target = "first", visibility = "public" },
]
```

The array retains order and repetitions in the common target model and link
publication evidence. The existing visibility-table form retains its private,
public, interface group order. Both forms use the same graph and native planner.

A format-2 target can declare the source headers intended for publication:

```toml
[[targets]]
name = "api"
kind = "interface"
includes = { interface = ["include"] }

[[targets.public-headers]]
root = "include"
files = ["example/api.h", "example/types.hpp"]
```

Each root belongs to the target's owning project. File names are explicit,
portable include paths relative to that root; include search directories do not
implicitly export their contents. Up to 64 roots and 65,536 files per target are
supported, with bounded names and rejection of duplicate/case-colliding paths,
source escapes and private build-state inputs. Existing manifests retain their
behavior when this optional inventory is absent.

`<vix/engine/NativePublicHeaders.hpp>` provides
`project_native_public_headers(target, sourceRoot, format)`. It returns owned
source paths and include names after local validation, without running tools or
using the CLI or Registry. This inventory describes source headers. A publisher
must bind the bytes it copies and its successful publication using the normal
fingerprint and artifact contracts; projection alone does not certify content.
Official SDK membership remains distribution policy.

`Engine::build_native_library(request)` builds a selected local static/shared
library through that same pipeline and returns an owned `library` handle. A
dependency provider can attach it to `ResolvedNativeTarget::preparedLibrary`
while retaining the original source declarations and resolved edges. The native
planner consumes the published library instead of producing it again, preserving
public language requirements, static LTO linkage, generated includes and runtime
metadata. It validates matching toolchain/profile/SDK facts and inherits the
producer's input/publication observations through dependent publication. Immutable
snapshots are shared and deduplicated across transitive dependency paths; each
dependent operation still validates their current filesystem observations. This API
neither acquires sources nor authenticates a provider; source verification and
the choice of shared source/build storage remain explicit provider duties.
Prepared shared libraries preserve Engine-owned loader-relative runtime layouts
inside the consumer's verified bundle. Content-bound directory aliases retain
those layouts without rewriting the images or copying nested dependency trees.
Arbitrary imports keep the strict loader-relative policy; unowned search paths
and incomplete runtime provider closures are rejected explicitly.

`<vix/engine/NativeDependencyBuild.hpp>` provides
`prepare_native_dependency_libraries(engine, request, stateOwners)` for providers
that have resolved a dependency graph and chosen stable source/build locations.
It builds selected libraries in dependency order with the same Engine, preserves
their public usage requirements, and returns a graph containing verified
publication handles. Each call revalidates cached inputs and publications;
directory presence alone never admits a cached library. Consumer-only temporary
tool arguments and cleanup do not propagate into the shared dependency builds.

Source-package candidate identities are declared in
`packages/engine/vix.package.toml` and `packages/diagnostics/vix.package.toml`.
Their `prepare.toml` files belong to maintainer source preparation, not the
native manifest format. The integration workspace's `prepare_native_packages.py`
uses Engine's resolved source graph to generate each package's `vix.toml`,
preserving declared dependency boundaries and licenses. It produces a local
transport archive; Registry content identities, qualification and publication
remain the responsibility of the existing Vix package pipeline. Preparation
does not publish packages. These candidate versions are independent of the Vix
distribution version, and the additional Engine/Diagnostics APIs are not
automatically included in the distribution SDK.

External source-package CMake entrypoints, target definitions and installed
exports are generated from that same native model. Preparation recipes specify
only configuration names, dependency aliases and public target aliases; owner
`CMakeLists.txt` files do not supply another source graph. Public include roots,
transitive dependencies and existing `vix::engine`/`vix::diagnostics` aliases
remain available after installation and relocation. This compatibility projection
supports ordinary C/C++ library closures and OS predicates. Generated/imported
source closures and architecture/triple/API predicates require an explicit
export contract and are rejected here; they remain separate native capabilities.

The initial source candidates use `0.1.0` independently for Engine and
Diagnostics and pin their declared foundation dependencies exactly. They are
pre-release integration candidates, not published releases or a universal C++
ABI promise. Consumers build them with their own compatible toolchain. Public
entry points include `Engine.hpp`, native build requests/results and
`Diagnostics.hpp`; headers under `detail/` and internal bootstrap wire formats
remain implementation interfaces. Changing an exact foundation requirement
requires preparing and qualifying a new candidate rather than substituting a
different provider silently.

The `tests/consumers` directory is a separate CMake project for an installed
package prefix. It does not configure or link the CLI. Select `diagnostics`,
`engine`, or `both` to check independent and combined consumption:

```sh
cmake -S tests/consumers -B consumer-build \
  -DCMAKE_PREFIX_PATH=/absolute/path/to/package-prefix \
  -DVIX_CONSUMER_KIND=both -DCMAKE_BUILD_TYPE=Release
cmake --build consumer-build --parallel 2
ctest --test-dir consumer-build --output-on-failure --parallel 1
```

The Engine consumer builds and executes a small mixed C/C++ project, checks
unchanged reuse and header A-to-B-to-A restoration, and analyzes existing
compiler and uncorroborated runtime evidence. Its fixture and build state belong
to the consumer build directory. The Diagnostics-only consumer requires neither
Engine nor its foundation libraries. These are targeted consumption tests;
they do not establish qualification on unavailable platforms.

`NativeBuildRequest::targetTriple` explicitly asserts the target reported by the
selected drivers. For the GNU/Linux backend, a preconfigured cross compiler can
be supplied independently of the host compiler:

```cpp
vix::engine::NativeBuildRequest request;
request.projectRoot = ".";
request.target = "app";
request.targetTriple = "aarch64-linux-gnu";
request.compiler = "aarch64-linux-gnu-g++";
request.cCompiler = "aarch64-linux-gnu-gcc";
request.host.compiler = "c++";
auto result = vix::engine::Engine{}.build(request);
```

The triple does not install a compiler, inject opaque target flags or select a
runner. Both selected target drivers must match that triple, allowing only
conventional optional vendor spelling differences. Architecture, ABI, Android
API and WASI environment remain significant; contexts use observed target facts.
Their source groups, language discovery, platform requirements and generator
conditions use target facts. Host tools keep their own host compiler, profile
and context; target artifacts are never run by `build`. An explicit assertion
matching an already selected host compiler retains the compatible host context.
`request.host.targetTriple` supplies a separate native-host assertion when host
sources require compiler-target predicates. It must match the observed host
compiler and the running Engine's OS and architecture; it cannot select a
foreign executable for use as a host generator.
Compiler observations also retain pointer/`long` widths, character bit width,
byte order and the reported ARM calling convention. These data-layout facts
participate in toolchain and build-context identities. Host-tool admission
requires them to match the running Engine; an unchanged triple alone is
insufficient. Mixed C/C++ drivers must agree. Old identity records are reprobed
once; malformed or incomplete layout evidence cannot authorize host execution.
These checks describe data layout, not a complete system-runtime or C++ ABI.
Explicit cross targets must also match the backend's conventional machine widths
(including Windows LLP64), eight-bit bytes and the byte order fixed by x86 and
WebAssembly. A wrapper's `-m32` cannot certify an object as x86-64 merely because
the driver's configured triple remains unchanged. x32 and AArch64 ILP32 require
an explicit backend contract and are not admitted as ordinary 64-bit targets.

The existing `AR` selection controls target archives; `HOST_AR` independently
controls host archives. `<vix/engine/NativeArchiver.hpp>` exposes the same
read-only selection used by planning and tool identity. Explicit `AR` takes
precedence. MSVC uses its compiler-owned or configured `lib.exe`/`llvm-lib`.
Other non-Linux targets select `llvm-ar` beside the compiler or on the selected
`PATH`; a macOS host can additionally use its native `ar` for Mach-O archives.
Foreign targets never silently substitute a host GNU archiver. Executable
presence alone does not establish format or ABI compatibility. Cross-target Vix SDK
usage requires explicit matching SDK target metadata; shared-library imports
require their backend's declared runtime closure. Unsupported combinations fail explicitly. The CLI forwards
`-p`/`--platform` assertions to this same native model; standalone cross builds
require explicit emission. External CMake toolchain options are unchanged.
Platform tool environment inputs participate in the selected target's build
identity: Apple SDK/developer-toolchain/deployment selectors, and Windows
include/library paths and compiler/linker option variables. They do not by
themselves separate unrelated Linux or Android artifact contexts. Metadata probe
reuse also observes these selectors before a compiler's target is known.
Host generators receive these settings only through the existing explicit
`HOST_` environment boundary (for example `HOST_DEVELOPER_DIR` or `HOST_INCLUDE`),
or their closed host environment. An otherwise unconfigured Windows host build
can reuse an installed Microsoft developer environment through `vswhere` and
its installed binary DevShell module. Explicit compiler/SDK selections retain
authority. The resolver captures only a bounded allowlist into a closed child
environment, without installation or parent-process mutation. Host generators
resolve their own host environment independently of the target. This does not
establish a hermetic compiler closure or real-platform qualification.
`NativeBuildResult.environment` owns the effective target child environment for
frontends that subsequently execute the produced artifact. An absent value
preserves ordinary inherited execution. The same read-only discovery is
available from `<vix/engine/NativeHostEnvironment.hpp>`.
That compiler environment is not an application's universal environment.
`prepare_native_tool_runtime_environment` in `NativeRuntime.hpp` carries only
the selected Windows runtime `PATH`, retaining application inheritance and
explicit child `PATH` overrides. It does not copy compiler-only variables or
modify the parent process. Other host operating systems are unchanged.

`NativeBuildRequest.sysroot` selects a GNU-compatible target SDK root; relative
paths belong to `projectRoot`. `host.sysroot` independently selects the host
root and is never inherited from the target. CLI `build --sysroot PATH` uses the
caller's working directory for relative paths; standalone use requires explicit
`--emit`. Raw compiler/linker arguments cannot replace this structured selection.
An explicit override must be reported by the actual preprocessor. Android
Clang's implicit SDK may instead be observed from its bounded printed link
command: a coherent API/ABI/general library-search tuple and CRT operands are
required when no root option is printed. No command parsed from these reports
is executed. Requested, reported and resolved roots are distinct toolchain
facts and participate in context identity.
An ignored override or missing root fails before tasks run. Explicit-root Linux links also bind the driver-selected CRT and runtime files
to publication receipts. Root bindings and the
finite observed header/runtime closure are checked before publication; Apple
SDK settings, when present, are also observed. There is no recursive SDK scan,
implicit installation, target runner or claim of complete hermeticity.

Actual cross tests require installed target drivers and inspect the target
machine format; they do not certify execution on that target.

`inspect_native_artifact` reads bounded ELF, COFF/PE, Mach-O, WebAssembly and
self-contained archive headers without executing a tool. It also recognizes
LLVM bitcode and Mach-O universal slices. `native_artifact_target_issue` rejects
demonstrable format, machine and width contradictions; header recognition alone
does not establish complete binary validity, system-runtime or C++ ABI
compatibility. Bitcode and WebAssembly retain unknown machine facts when their
headers cannot establish them. Thin archives require a declared external member
closure and remain unsupported. Limits are 65,536 archive members, 64 universal
slices, nesting depth 3 and 16 MiB of inspected header bytes.
Short-format COFF import members retain their reported DLL names and validate
their string extents and type flags. A `.lib` containing these imports cannot
stand in for a declared static archive: it requires an explicit shared-library
and runtime contract. DLL names remain evidence and are never opened during
inspection. Names are bounded to 4,096 bytes each and 256 distinct DLLs. This
does not enumerate legacy `.idata` objects and does not prove a complete
runtime closure or the availability of a Windows SDK. `peImages` records PE
DLL/executable kind, optional export identity, ordinary imports and RVA-based
delay-import names. The reader validates file-backed section/RVA bounds and
rejects ambiguous overlaps, malformed tables and excessive names without opening
any referenced DLL. VA-based legacy delay-import descriptors fail explicitly.
This metadata is not a Windows loader or a proof of C++ ABI compatibility.
COFF objects and archive members also retain their raw `.drectve` sections in
`coffLinkerDirectives`, including ordinary/bigobj and indirect section names.
Evidence preserves member order and duplicate directives; only trailing NUL
padding is removed. No directive is executed or treated as an authorized file
path. A linker-input resolver must interpret library requests and account for
archive-member selection before claiming a runtime closure. The reader checks
section/string extents and bounds this evidence to 65,536 section headers,
4,096 directive sections and 1 MiB of combined directive bytes.
Mach-O inspection also retains reported Apple platform IDs, minimum deployment
versions and SDK versions from modern and legacy load commands. These are
artifact-reported facts, not identification of an installed SDK or proof of ABI
compatibility. A known iOS/simulator-only object is rejected for a macOS target;
unknown deployment metadata remains unavailable. Platform facts stay associated
with their archive members and selected universal slices. Multiple platforms
follow the `MH_SIM_SUPPORT` contract. Bounds also include 65,536 load commands,
32 platform facts per machine and 256 distinct machine variants. Native macOS
output-validation receipts from before this policy are requalified once.
WebAssembly import/memory metadata supplies an observed address width when all
reported memories use one model. Contradictory wasm32/wasm64 objects, modules and
archive members are rejected. Empty and mixed-memory modules retain unknown
pointer facts. The reader skips code/data payloads, uses a 4 KiB buffer, accepts
padded valid integer encodings and rejects truncated/overflowing metadata.
Limits are 65,536 sections/imports/memories and 4,096 bytes per import name within
the existing 16 MiB total read budget. This is structural admission, not full
WebAssembly validation, instruction analysis or a WASI runtime qualification.
WASI receipts predating this memory-admission policy are requalified once; other
platforms retain their existing native validation identity.


The native planner validates imported static libraries before execution and
new machine outputs before publication. An incompatible output cannot certify
a successful receipt or replace an older valid artifact. The validation
contract separates legacy cache keys once; unchanged qualified builds retain
normal object and link reuse, without rescanning published archive headers.
Compiler command construction separates logical output identities from physical
operation-owned destinations; dependency targets remain stable through staging.
Required compiler scratch outputs are limited to 64 ordinary files inside the
primary output's owned temporary directory. They are validated before publication
and retired after success, failure or cancellation. They are neither published
as requested artifacts nor required to reuse a verified cached primary output.
An incomplete scratch set cannot certify a successful publication.

An explicitly selected Android Clang/NDK target can also produce executable and
shared ELF artifacts using its installed target headers and runtimes. No NDK is
installed or downloaded. C/C++ and transitive native/package targets use the
same planner, cache, link receipts and publication gates. Target triples must
match the observed driver and data layout; a host SDK prefix is not substituted.
The driver-reported final link command identifies the actual linker, CRT files,
library search order and runtime libraries. Their content identities and bounded
lookup observations participate in link reuse and publication validation. The
collector follows `INPUT`, `GROUP` and `AS_NEEDED` file-list scripts, bounded
`OUTPUT_FORMAT` declarations, script-relative inputs and explicit sysroot prefixes; unsupported
scripts or missing/incompatible libraries fail explicitly. Limits are 512 files,
128 MiB per runtime file, 256 MiB total runtime bytes, 128 search roots, 4,096
observations and 16 KiB per supported linker script. It does not execute printed
commands, enumerate a whole SDK, promise a hermetic compiler closure, deploy
Android runtime libraries or execute target programs. Android shared imports use
the explicit runtime-closure contract below. Android IPO/LTO reuses the existing
compiler/backend and archiver observations. LLVM bitcode archives do not certify
a machine ABI by themselves; the selected linker and published ELF machine facts
remain required. Other cross-target shared imports, sanitizers and non-Android
cross IPO still require their separate backend capability contracts.

Android ASan, UBSan and combined SAN use this same native compilation/link
policy with an observed Clang/NDK API and sysroot. TSan requires AArch64 or
x86-64 and API 24 or newer; earlier libc API levels and 32-bit TSan are rejected
explicitly. The actual link command must name compatible, content-observed
sanitizer runtime inputs before a final artifact can be certified. Missing or
incompatible runtimes fail without replacing the previous artifact. This does
not deploy sanitizer libraries, configure device launch environments or establish
target execution support. The targeted NDK tests inspect real ELF dependencies,
warm reuse, restored-time input changes and mutations of operation-owned runtime
copies; the installed NDK remains unchanged.

WASI core modules use the same native graph, archive tasks, scheduler and
transactional artifact publisher. Executable targets produce `.wasm` files;
static dependencies remain self-contained archives. Driver-selected CRT and
library contents are validated as WebAssembly inputs, preserving wasm32/wasm64
separation. ELF runtime search-path options are not injected. `all`, dependency
reports, link maps and ordinary incremental reuse retain their shared contracts.
Default-library builds require usable target headers and driver-selected runtime
inputs. When the caller explicitly selects `-nostdlib` or `-nodefaultlibs`, through
linker arguments or `LDFLAGS`, compiler facts remain independent of an installed
C++ SDK. Such projects must provide their entry point and all required symbols;
this does not supply a replacement libc/libc++ or establish runtime execution.
For example, with preconfigured target drivers and an available linker:

```sh
CC=wasm32-wasi-clang CXX=wasm32-wasi-clang++ AR=llvm-ar \
  vix build app -p wasm32-unknown-wasi -l -nostdlib -fuse-ld=/path/to/wasm-ld -e artifact,link-map
```

No target runner is selected implicitly. Shared libraries/imports, unqualified
thread/exception runtimes and sanitizers fail explicitly. Preview2 executable
components require a component-aware publication contract; core-module output is
not accepted as proof of that capability. Real WASI SDK/runtime execution and
Preview2 linkage remain separate qualification/implementation requirements.

Explicit non-Linux triples can emit `preprocessed`, `assembly`, `object` and
`dependencies` with a preconfigured GNU-compatible driver. The Linux-hosted
Clang fixtures produce COFF for Windows, Mach-O for macOS, ARM64 ELF for
Android and WebAssembly for WASI. These are cross compilation tests, without
execution or SDK/runtime qualification. Windows object filenames use `.obj`.
The compiler-only probe has separate records and leaves standard-library/ABI
fields unknown; it never substitutes a host SDK. macOS, Android and WASI static
targets can also publish archives, including `-e all`, through the common archive
and transactional publication pipeline. An observed MSVC-dialect compiler can
produce native Windows executables, static libraries and DLLs through these same
tasks. Installed LINK/LIB-compatible tools are resolved from its toolset or the
configured environment; SDK/CRT include and library roots come from the supplied
native developer environment, without provisioning. DLL consumers use the produced
import library, while the DLL remains the runtime artifact. Debug PDBs, potential
import libraries and requested maps participate in the successful publication
receipt. Native Windows source/command paths use UTF-8 at string boundaries.
MSVC assembly listings use `.asm`; GNU-compatible compiler listings retain `.s`.
These implementation contracts do not establish real Windows SDK qualification.
Native MSVC compile, LINK and LIB tasks retain their logical argument order and
use Engine-owned response transport when the escaped UTF-8 command exceeds a
conservative 32,766-byte boundary. The physical file uses an explicit UTF-8 BOM
and the shared Windows quoting rules; it is private to one process operation,
content-verified before and after execution and removed through RAII. The
logical arguments remain the cache and diagnostic identity. At most 16,384
arguments and 16 MiB of response contents are admitted. External or nested
`@files`, invalid UTF-8 and control-character injection are rejected. Short
commands and non-MSVC tasks do not create response files. An injected executor
cannot certify this Engine-owned input lifetime. These files are transport,
not another persistent cache. See [Microsoft's Unicode tool input contract](https://learn.microsoft.com/en-us/cpp/build/reference/unicode-support-in-the-compiler-and-linker).

Android link maps use its actual
linker operation; other cross-target sanitizers and IPO still require their
separate backend capability contracts. Explicit
PIC/thread requirements that the COFF/WASI backend cannot model fail explicitly;
WASI exception requests require an exception runtime this backend does not provide.
This capability uses the existing native task, dependency and artifact pipeline;
it does not implement the MSVC `cl` backend.

Archive command construction distinguishes GNU `ar` syntax from the MSVC
librarian dialect. The native planner uses the same constructor for logical
and staged destinations, preserving object order and the existing publication
receipt. An observed MSVC family selects a compiler-adjacent `lib.exe` or
`llvm-lib`, then the configured developer PATH; an explicit `AR` remains
authoritative and must implement the selected dialect. LLVM COFF archive tests
do not establish an operational Windows/MSVC final-link or SDK runtime backend.

Mach-O executable and shared-library targets also use the common native graph.
Darwin links use `-dynamiclib`, `@rpath` install names, `@loader_path` runtime
search paths and the linker's own `-map` operation. Versioned libraries publish
`libname.version.dylib` with relative runtime and unversioned aliases. Their
current and compatibility versions must fit Mach-O's 16/8/8-bit fields, with
compatibility no greater than the current version. Native private shared
dependencies remain part of the observed link closure without exporting their
compile requirements. Temporary link search paths prefer staged artifacts;
they do not enter the persistent command identity.

The Linux-hosted x86-64 and ARM64 tests build runtime-free Mach-O graphs with
Clang and Darwin LLD, including static/shared dependencies, intermediate outputs,
profile isolation and failed-link recovery. These tests neither execute macOS
programs nor qualify an Apple SDK. Default-library builds still require usable
target headers and verified runtime inputs. Cross shared imports still need
their separate runtime admission contract. A compatible GNU-style macOS host compiler may also
build host generator tools; target architecture/data-model checks still apply.

The driver-selected macOS SDK link closure accepts bounded TBD v4 YAML and v5 JSON metadata.
Selected-target reexports, including embedded stub documents and SDK-relative
external libraries, join the existing content and path observations. Framework
lookups reported by the driver use its explicit search paths and the observed
sysroot's framework directories. An absent provider never falls back to an
unobserved host SDK. Competing image/stub providers are rejected rather than
guessing version-dependent linker preferences. Named framework system
requirements use this same observation path; raw `-framework` arguments remain
restricted instead of introducing opaque file inputs.
Darwin `-search_paths_first` and `-search_dylibs_first` linker arguments retain
their global, last-occurrence-wins order. The observed library closure follows
that choice across all search directories before certifying artifact reuse.
The actual linker's bounded version evidence selects Apple ld or Mach-O LLD
lookup semantics; unknown families fail explicitly. This distinction includes
the placement of `.so` providers in dylibs-first searches. Absolute search paths
are rebased through the selected SDK when the corresponding directory exists.
Reexports search external providers before embedded stub documents, retaining
both selected content and observed misses so provider creation/deletion also
invalidates linkage. Multiple SDK overlays require a separate contract and are
rejected rather than resolved by an unverified ordering.

Text-stub metadata is limited to 4 MiB, 128 documents, 64 target names per
document and 256 reexport groups/libraries. Unsupported versions, YAML aliases,
arbitrary tags, folded strings, flow maps and unknown schema extensions fail
explicitly. Symbols remain data; the selected linker validates their semantics.
JSON v5 shares this dependency model, defaults omitted group targets to the
declared target list and rejects duplicate mapping keys, control characters,
noninteger numeric fields and nesting beyond 16 containers. Conflicting
target-specific install names fail explicitly because selected linker versions
do not provide one common interpretation. No general YAML engine is embedded.
Mach-O inspection also retains bounded loader identities, library references
and runtime paths without opening the named files. SDK dependencies require
explicit absolute install names resolved within the observed sysroot; implicit
external `@rpath` SDK lookup is unsupported. Owned synthetic SDK fixtures test
these contracts, including invalid inputs and failed-link recovery. They do not
establish Apple SDK authenticity, runtime deployment or execution compatibility.

`object,disassembly` explicitly inspects each selected compilation object and
does not request linkage or archiving. Reports identify the published object,
its content and the inspection tool; they do not describe a final executable.
Cross-format inspection requires a compatible `llvm-objdump` next to the
compiler or on its selected PATH. A missing tool or failed inspection is an
error. `disassembly` alone retains final-artifact inspection semantics. Compatible
cross-target archives, static imports and already supported Linux cross-linked
artifacts can be inspected this way, without
executing target code or establishing SDK/runtime/full ABI compatibility.

`DependencyFile.hpp` also exposes explicitly selected MSVC
`/sourceDependencies` Version 1.2 parsing and file-input validation. These
operations reuse the common dependency model and object cache; they never
interpret JSON as proof of successful compilation. The caller binds the output
object to its own compilation transaction, since the report identifies only
its source. Includes, imported BMI files and header-unit files are retained.
Unknown fields/versions, duplicate keys and incomplete reports fail with a
structured failure return and a diagnostic. Limits are 16 MiB per report,
JSON depth 16, 524,288 parse events, 65,536 distinct files and 128 KiB per path.
Parsing does not open reported files; the separate matching operation checks
explicitly supplied native file inputs. This API is a backend building block,
not an operational MSVC native planner or a C++ module resolver.

`resolve_msvc_compilation_policy` provides separate MSVC Debug/Release argument
policies, dynamic/static CRT selection, nonfatal default warnings and the ASan
argument policy. Unsupported sanitizer/profile combinations return no policy.
Internal command construction selects a GNU or MSVC dialect from compiler
facts; MSVC uses its own language, output and dependency switches rather than
translated GNU flags. These command contracts are fixture-tested; they do not
establish an available Windows SDK, sanitizer runtime or operational MSVC backend.

Compile tasks select `CompilerDependencyFormat` explicitly. The common graph
executor and native publication pipeline consume the selected report through
`read_compiler_dependency_file` and `compiler_dependency_file_matches`. MSVC
`Data.Source` must name the expected file; an include cannot impersonate it.
The existing object cache retains the report's exact bytes, and MSVC task cache
keys distinguish this evidence contract. Explicit compiler environments are
forwarded to the process and participate in the common
`build_task_configuration_hash`, object cache and graph identities. Restoring a
graph cannot mark outputs clean when their producer configuration changed.
Default GNU task identities remain unchanged. The legacy graph
snapshot format rejects tasks whose evidence or environment it cannot preserve,
before touching an existing snapshot. Native build-state receipts retain their
existing publication contract.

The Engine reads the manifest, validates local targets, resolves their closure,
selects a compatible build context and executes a single shared task engine.
An unchanged build succeeds with zero tasks. The result owns its project,
plan, artifacts, execution diagnostics, events and task results. Compiler
warnings remain available on successful compilations. `diagnosticsComplete`
signals whether bounded analysis retained all findings. Source,
dependency, link-input and successful-publication evidence remain necessary
for cache reuse. Manifest and supplied configuration identities are checked
again before publication.

A dependency provider may supply `resolvedTargets`, the exact root manifest
SHA-256 in `resolvedManifestIdentity`, and additional `configurationInputs`.
SDK usage requirements are supplied as resolved local data. These interfaces
do not authenticate sources: providers must perform their mandatory integrity,
lock, provenance and revocation checks before constructing the request. Engine
validates native constraints without acquiring or resolving packages itself.
Unresolved package declarations fail rather than selecting system libraries.

`NativeSdkUsage::targetPlatform` describes the provider-declared SDK OS and
architecture; `compilerTarget` optionally constrains the exact compiler target,
ABI and OS/API version, and `cxxStandardLibrary` names the expected observed
family (`libstdc++`, `libc++` or `msvc-stl`). Engine's `native_sdk_target_issue`
checks these declarations against the selected target and available compiler
observations. Partial or contradictory facts fail before compilation. An exact
compiler-target constraint does not imply arbitrary SDK version compatibility.
Legacy usage without target facts remains host-only. Declared target facts join
the native context identity; no SDK filesystem inventory or network request is
performed by this admission API. Binary input validation is still required and
these facts alone do not prove a complete C++ ABI or runtime closure.

SDK providers can alternatively load an imported/interface-only `vix.toml`
through `load_native_sdk_project` in `NativeSdkProject.hpp` and place its owned,
immutable result in `NativeSdkUsage::nativeProject`. Explicit component names
map to local SDK targets. The common native parser, validation and planner
preserve ordered edges, private static link dependencies, interface compiler
requirements and minimum language standards. The SDK project cannot contain
source builds, generators, package acquisition, workspace members or tests;
it cannot be combined with the legacy flattened SDK descriptors. Compiled
SDK projects require explicit target, C++ library and applicable ABI facts.

The planner binds the SDK document and its source-directory locator and
observes the actual imported artifacts. A changed document invalidates an old
load result before execution. These are build correctness checks, not SDK
authentication: providers must still authenticate their metadata and verify
the expected distributed content. Loading a project performs no compilation,
process execution or network access. This API does not define an installed
distribution's JSON format or publish a new SDK automatically.

The provider overload additionally accepts SDK-relative artifact SHA-256
assertions and an explicit observation argument. Selected final-link imports
and runtime images join the existing guarded configuration inputs; incomplete
evidence fails before executing build tasks. Compiler-only emission does not
require bytes from an unused link artifact. The assertions belong to the
provider's trust policy; Engine validates their use without authenticating the
provider. SDK path containment is checked again for each operation, and
prepared-library consumers must retain the producer's required content facts.

Resolved SDK shared components supply `NativeSdkComponent::runtime` with the
actual image's absolute path, loader name and expected SHA-256. Managed
providers use `NativeSdkUsage::managedRuntimes`; their link operands and expected
link-library digests remain separate. Windows therefore pairs a COFF import
library with its PE DLL rather than copying a `.lib` as a runtime. Static SDK
archives need no runtime image. Legacy host ELF/Mach-O providers can retain their
same-file runtime contract. These inputs join the same bounded native import
inspection, transitive runtime closure, private content-identified bundle and
publication checks as project imports. SDK link operands are bounded to 256 MiB
per file and 1 GiB per selected closure; copied runtime images retain the separate
64 MiB/file and 256 MiB/closure limit. Backend-specific linker input limits still
apply. There is no second SDK runtime cache.
Foreign platform libraries never fall back to host SDK lookup. Platform runtime
families are recognized narrowly; Android availability is additionally checked
against the selected NDK's API-specific stubs. This is not a full runtime ABI
compatibility proof or a replacement for platform execution qualification.

`stopRequested` is borrowed until the call returns. Signal forwarding is
explicitly opt-in and has single-owner process scope. `onEvent` callbacks run
serially after the native transaction and signal ownership have ended, so
reentrant builds are permitted. They receive borrowed event references;
exceptions are ignored. Frontends needing live events can use the lower-level
`execute_native_plan` interface while managing `NativeBuildLock` themselves.
A frontend owning interruption handling throughout preparation can pass its
`InterruptionScope` to the explicit borrowed-scope overload; that scope must
remain alive through execution and publication.
The process environment must remain stable throughout a build operation.
`NativeBuildRequest::environment` optionally supplies a validated, closed target
tool environment. Lookup, compiler observation, planning and child processes
use the same values; all declared variables participate in the context and
task identities. An absent environment preserves inherited behavior. The
target environment is independent of `host.environment` and is never copied
into host-tool builds. Untracked compiler/linker options are still rejected.
Windows explicit process environments use validated UTF-8 names and values,
ordinal Unicode case-insensitive overrides and name ordering, and a double-NUL
terminated UTF-16 block. The resulting block is bounded to 1 Mi UTF-16 code units;
invalid encoding or oversized blocks fail before process creation. Closed native
environments reject Unicode-equivalent duplicate names on Windows. POSIX names
retain their case-sensitive byte semantics. Unicode key spelling may conservatively
affect an explicit environment's identity even when Windows considers two keys equal.
Windows process arguments also require UTF-8 without NUL and use one CRT quoting
implementation for legacy execution and bounded observation. Invalid encoding,
prequoted executable names, NUL-containing working directories and commands over
32,766 UTF-16 units fail before process creation. Empty arguments, Unicode,
embedded quotes and trailing backslashes remain data. Selected absolute tools
are supplied explicitly to `CreateProcessW`; relative calls retain native search.
Compiler selections are resolved from the invocation directory and bound to
that selected absolute executable before tasks run in the project directory.
The existing `execution.tasksRun` counter counts successful scheduled tasks;
`taskResults` carries failure and process-start facts, and `plan.cachedObjects`
identifies compile-cache hits.

Native compiler identities bind the selected executable's current bytes using
the common local file fingerprint, in addition to its selected path and compiler
facts. Persistent probe records require that content identity; legacy records
are reprobed. Compiler byte changes separate build contexts and compilation
keys even when size and modification time are restored. Returning to identical
compiler bytes can reuse the matching context. `native_toolchain_identity_material`
provides the shared representation used by Engine, host tools and frontends.
This is local build identity, not compiler authenticity or complete SDK/runtime
provenance; script wrappers still require fresh probing. Probe records are
bounded to 1 MiB, reject metadata symlinks, and are atomically
replaced through an owned staging directory. Concurrent complete records remain
safe optimization hints; normal Engine builds retain their transaction lock.
A compiler replaced during observation cannot certify mismatched probe facts.
The same preprocessing probe records an identity for its macro directives and
continuations. Observed predefine changes participate in compilation keys and
persistent contexts, even when a wrapper's path, bytes, version and triple are
unchanged. Probe cache schema 7 requalifies older records once; ordinary native
compiler cache hits add no probe process. This finite observation does not
discover arbitrary wrapper inputs. Compiled wrappers depending on additional
environment variables must receive those variables through an explicit closed
tool environment; arbitrary external files or services are not a hermetic closure.
Standard-library probes retain the headers actually reported by the compiler,
their SHA-256 content identities and bounded native lookup observations.
Inherited include/search environment changes invalidate the probe record too.
A discovery run and a second verified run bind newly observed facts to stable
inputs; warm reuse verifies those inputs without running the probe again.
The same observations reach native planning and publication. Limits are 1,024
reported files, 4 MiB per file, 32 MiB of header bytes, 64 search roots and 2,048
path observations. Candidate lookup parents are observed without recursively
enumerating an SDK. These facts cover this probe's finite include closure,
not every compiler internal, SDK file or runtime library.
Compiler-reported paths and input fingerprint keys preserve `..` components:
`link/../header` must resolve through the link, not a lexical sibling. Redundant
dot components are removed without filesystem access. Distinct logical inputs
remain distinct even when lexical cancellation would give the same spelling.
Reported source aliases remain dependencies in addition to the selected source.
Probe and compiler include lookup reuse one bounded symlink-binding traversal;
rebinding an alias A-B-A cannot certify an unchanged in-flight observation.
Older compiler probe records are reprobed once to establish this contract.
Optional `InputFingerprintSession` arguments share tool byte observations within
one planning phase. Engine starts fresh phases after producer execution and at
publication; no persistent metadata-only shortcut is introduced.

Windows input observations use full native file IDs and opened read handles
(Windows 8 or later SDK target). A content read excludes concurrent in-place
writers while allowing atomic replacement; path and handle observations are
checked before accepting the bytes. Handles are released at the end of each
operation, so the session does not keep user sources write-locked. Windows
content is reread on each operation: journal/metadata equality alone does not
establish unchanged bytes, including writes through existing mapped views.
The sharing mode excludes ordinary data writers during a read; it is not a
filesystem snapshot or protection against already writable mappings. Unknown
reparse providers and unreliable reads are rejected. These observations do not
establish an operational MSVC build backend. Cache manifest paths use UTF-8
without a locale-dependent conversion; failed input hashes cannot form keys.

Windows include namespace observations bind the owner/group/DACL descriptor,
file attributes and an actual read-access observation. The effective primary
token's user, integrity level, groups, restrictions, privileges and relevant
execution settings have a bounded identity, checked against token mutation.
These queries do not enable privileges or modify access controls. Thread
impersonation and AppContainer execution are explicitly unsupported for this
observation backend; a child compiler uses the primary process token. Unknown
or inaccessible security metadata fails observation instead of implying trust.
Symlink/junction lookup targets also bind a bounded `FSCTL_GET_REPARSE_POINT`
record. The decoder validates Microsoft symlink/mount-point extents and flags;
lookup identity uses original UTF-16 target units and relative/absolute mode,
excluding print-only names and padding. Junction traversal does not depend on
the standard library classifying a mount point as a symlink. Logical drive/UNC
roots remain observed without querying an ambient drive-relative `C:` prefix.
Unknown providers and incomplete reparse observations fail closed. This is a
namespace binding guarantee, not a persistent content-trust mechanism.

`native_toolchain_build_controls_issue` dispatches an observed compiler dialect
without treating MSVC arguments as GNU options. The MSVC LINK validator admits
bounded scalar tuning such as `/OPT`, `/WX`, desktop `/SUBSYSTEM` and mitigation
switches. Undeclared libraries/search paths, response files, target selection,
LTCG, debug sidecars and output controls remain outside raw argument admission.
Sanitizer argument policy is separate from actual SDK/runtime availability.
These pure checks do not establish an operational Windows final-link backend.
MSVC link environment admission retains current-directory-first `LIB` search
order, using the same bounded root resolver as compiler `INCLUDE` observation.
`LINK` and `_LINK_` retain their prepend/append argument order and cannot inject
untracked inputs or replace Engine-owned output controls. Both variables enter
Windows toolchain context identity. This validates declared configuration; it
does not certify the availability or ABI of a Windows SDK/runtime installation.
The internal COFF input observer follows a conservative closure of default-library
directives in existing objects and archive members. It binds selected file bytes,
ordered search candidates and alias/absence observations without enumerating SDK
trees. Limits are 8,192 files (512 implicit providers), 4,096 library references,
256 MiB per file and 1 GiB of unique input bytes. Unknown directives, contradictory
machines, opaque bitcode and incomplete observations fail explicitly. An absent
reference from a potentially unselected member is retained as uncertain evidence;
it is not reported as a proven link failure. This observer does not select archive
members, deploy runtime DLLs or establish operational Windows linkage by itself.
Native MSVC AddressSanitizer linkage retains finite documented installed runtime
library families and their required PE DLLs for x86/x86-64. Candidate lookup uses
the selected tool directory, declared library roots and bounded native PATH
entries, without a recursive SDK scan. Their bytes and path bindings join the
existing input evidence; missing or incompatible runtimes fail explicitly. The
[MSVC runtime reference](https://learn.microsoft.com/en-us/cpp/sanitizers/asan-building)
describes the modern and older runtime layouts. This is a conservative finite
closure, not a reimplementation of LINK inference or runtime provisioning.
Uninstrumented native LINK commands disable ASan inference. Raw options,
`LINK`/`_LINK_` and object directives cannot contradict the selected sanitizer
policy. Real sanitizer execution and Windows SDK qualification are separate.
The provisional `BuildTask::nativeLinkInputs` contract requests COFF observation
after producer dependencies finish and before Engine-owned LINK execution.
The command must match its explicit machine, ordered operands and complete
declared output set. Output files must initially be absent in staging; multiple
producers cannot share a native linker output slot. External task executors
cannot supply these observations.
Engine freezes the consumed `LIB`/`LINK`/`_LINK_`/`PATH` variables, retains native read
leases where available and validates input snapshots again after the process.
Successful task results own their structured snapshot; it remains independently
verifiable after execution. Completed outputs also receive bounded SHA-256
identities (1 GiB/file, 2 GiB/set). Native publication revalidates task binding,
inputs, the complete output set and published bytes before recording successful
linkage. Implicit library identity joins the existing receipt; no second cache
or persistent metadata-only trust is introduced. Surviving input witnesses remain
available after publication. This does not assert that every potential archive
reference was used or establish the complete high-level Windows backend.

`LinkerIdentityEvidence::selected_program` observes an already selected absolute
linker program, without executing it or accepting driver search/selection
options. Its executable observation is bounded to 256 MiB. Identities retain
UTF-8 logical/resolved paths and current content witnesses. Missing tools remain unresolved; Windows no longer substitutes a
nominal compiler-selected label for observed linker bytes. GNU-compatible
driver queries keep their existing bounded process/evidence contract.

With an explicitly observed MSVC dialect, native environment identity resolves
an installed `link.exe`, `lld-link.exe`, or `lld-link` beside the selected
compiler before searching its configured `PATH`. Invocation names and logical
paths are retained. The existing librarian resolver receives the same observed
dialect, and explicit `AR` selection remains authoritative. No compiler, SDK
or developer environment is provisioned by this lookup. An absent tool remains
unresolved rather than selecting a GNU host linker.
The finite adjacent-program observer is shared with compiler probing. Linker
observations bind `msobj140.dll`, `msvcp140.dll`, `vcruntime140.dll`, and
`vcruntime140_1.dll`, including their absence; debug-stage observation can also
bind the adjacent PDB components. The same 256 MiB/file, 512 MiB/toolset limits
apply. These conventional candidates do not establish a complete Windows
loader closure or operational SDK/runtime support by themselves.

An explicit `NativeLinkInputRequest::optionalImportLibrary` may identify only
its command's DLL `/IMPLIB` output. Owned completion records its actual presence
or absence; exports alone do not determine presence across compatible linkers.
Publication binds this evidence into the existing associated-output receipt,
retires an obsolete file in the declared output slot when absence is observed,
and retains absence in returned input snapshots. An unexpected output after
completion invalidates publication. Required images, PDBs and maps remain
required. Output destinations cannot collide, including Windows ordinal case
aliases. File retirement never removes a directory or traverses an old alias.
`NativeAssociatedArtifactKind::debug_database` admits a matching owned PDB up to
1 GiB with bounded streaming reads; import libraries, maps and ordinary ancillary
files have a 64 MiB limit. Non-default associated roles require matching native LINK
evidence. Published import libraries must be target-compatible archives; known
DLL-name contradictions fail, and the linked/published image basename must
agree. Descriptor-only import libraries can lack short import-name evidence;
owned command provenance is retained without claiming complete ABI validation.

On Windows, the compiler identity observer uses an owned metadata translation
unit, `sourceDependencies` 1.2 and a produced COFF object. Two successful
observations must agree on compiler facts, header bytes and lookup bindings;
temporary source/output locators are excluded from the retained record.
The finite dependency collector is shared with GNU-compatible probes. It also
binds conventional adjacent MSVC frontend/backend/runtime DLL candidates,
including their absence, without claiming a hermetic Windows loader closure.
MSVC compiler-stage observation uses these finite file observations instead of
GNU driver queries. Content is bounded to 256 MiB per tool file and 512 MiB per
toolset observation. The native plan retains observed byte identities and read
limits in its existing toolchain inputs for execution/publication validation;
metadata equality alone does not certify those files. This does not establish
MSVC linker/LTCG capabilities or a complete Windows loader/runtime closure.
The observer requires configured include roots for SDK headers. `CL`/`_CL_`
use bounded Windows argument parsing (1,024 UTF-16 units per value), including
quoted Unicode paths and their first-`#` substitution. Supported compiler
options retain native prepend/append order and include-root observations;
opaque inputs, source additions and Engine-owned output controls are rejected.
The probe and native compile command use the same bounded environment-root
resolver. Namespace observations retain source-folder, `CL`, explicit `/I`,
`_CL_` and `INCLUDE` lookup priority without injecting environment roots as
additional compiler options or walking an entire SDK. At most 63 distinct
environment roots are admitted, leaving one slot for the translation unit.
Inherited `CL` and `_CL_` sanitizer options must agree with the requested
diagnostic mode before generator preparation and again during native planning.
This consistency check never substitutes for observing the target sanitizer
runtime. MSVC compile commands also reject a scalar policy from another command
dialect or include inputs hidden inside that policy.
Declared compiler environment options bind the existing build-environment
identity separately from compiler-reported macro facts, including when a
macro is unused by the metadata source but changes a consumer's translation unit.
Compiler-only observation
does not establish an available SDK or runtime. These identity facilities do
not yet enable the protected Windows final-artifact planner.

Native final-artifact planning also fingerprints the actual archive tool and
compiler-resolved linker. `NativeBuildInputSnapshot` retains the driver's
ordered linker selection; full validation rechecks it at execution and
publication gates, including inherited host-tool snapshots. A newly selected
higher-priority linker invalidates an old plan even if the previous linker
file remains unchanged. Byte identities share the operation's input sessions.
Full `native_input_snapshot_matches` and `native_plan_configuration_matches`
may run bounded compiler metadata queries; their optional observation argument
carries caller cancellation and tighter query limits. Engine preserves the
cancelled result and retires the owned metadata process. Generic tool identity
lookups keep script execution disabled; native callers explicitly enable
metadata queries after qualifying a GNU-compatible driver.

Foreign GNU-compatible drivers resolve their linker through the command reported
by `-###`, rather than assuming that every LLVM target uses `ld.lld`. This also
preserves versioned WebAssembly linker selections. Callers can explicitly request
this evidence with `LinkerIdentityEvidence::driver_command`; GCC link-wrapper
observations bind both `collect2` and its selected GNU linker. These dry-run
queries use an operation-owned output path, suppress terminal output and retire
their descendants. They identify tools, not platform SDK compatibility.
Optional `NativeBuildInputSnapshot::toolFileObservations` retain operation-scoped
file witnesses for frontends that also need validation before cache reuse and
after compilation. They are not persistent trust records.

GCC/Clang identity probes use an explicitly empty stdin stream and run from the
owning project directory, independently of frontend stdin. The observation is
bounded to 1 MiB and at most 15 seconds; tighter caller limits remain effective.
Probe descendants are owned and retired. Truncated, interrupted, timed-out or
incomplete evidence cannot populate the compiler identity cache. This probing
contract does not add native support for an otherwise unsupported toolchain.

`CXXFLAGS` and `CPPFLAGS` are rejected when nonempty because their effects are
not yet represented by the native manifest contract. Supported explicit linker
options and archiver selection retain their existing environment semantics.

Native manifest loading accepts at most 16 MiB per request. Ordered link
dependency expansion is bounded to 65,536 visits per target; reaching that
budget fails planning instead of producing a partial command. Native graph
traversal does not depend on the C++ call stack. Public, private and interface
requirements retain distinct compilation and linkage scopes.

## Native Manifest Versions and Languages

Format 1 retains its existing C++ declaration contract. Format 2 additionally
accepts `c-standard` in `[project]` and `[[targets]]` (`"c99"`, `"c11"`, or
`"c17"`, default C17), and optional target `language` (`"c"` or `"c++"`).
Without an override, `.c` sources use C and other sources use C++. A target can
contain both languages. Its C and C++ standard selections are independent.
Unknown versions, fields, types and language values fail explicitly. Package
contracts and lockfiles retain their own format-1 contracts.

`cxx-standard` declares a minimum language mode (C++20 by default). Library
and interface targets export that declared requirement together with their
public/interface dependencies. A private implementation dependency can raise
its owner's compilation mode without raising the mode of the owner's
consumers. Interface-only edges affect consumers rather than the owner's
sources. C compilation remains independent of C++ language requirements.
Workspace members retain their own project defaults. The format-1 CMake
compatibility projection applies the same default and minimum requirements.
`NativeBuildPlan::minimumCxxStandards` records computed C++ requirements even
when every object is cached, keyed by build target identity. Workspace display
names are available through `targetNames`. Raw SDK compile options cannot override language
standards; use native target declarations to express those requirements.

`c-standard` likewise declares a minimum C mode. Libraries and interface
libraries export their declared C minimum along public/interface edges;
private implementation edges affect only their owner. C++ sources ignore this
requirement. An interface with no C requirement does not impose C17 on a C99
or C11 consumer. `NativeBuildPlan::minimumCStandards` records the effective
mode of targets that compile C, including cache-only plans. Workspace members
keep their own C defaults instead of inheriting an unrelated root's default.

The C compiler comes from `NativeBuildRequest::cCompiler`, then `CC`, then
`cc`. C++ selection retains `compiler`, `CXX`, then `c++`. Drivers are resolved
before execution and independently identified. Pure C linkage uses the C
driver; actual C++ object and library inputs select the C++ driver. Current
SDK component metadata describes C++ requirements. Compilation warnings and
sanitizer policies apply to each language, without C++-only options on C tasks.
Language and compiler changes participate in artifact identity and successful
link publication evidence. Nonempty `CFLAGS` are rejected for C builds until
their effects can be represented by the manifest policy. A selected pure-C
closure does not require a C++ compiler. The legacy native-to-CMake bridge supports format 1
only; format 2 requires the native Engine backend. External CMake projects keep
their existing configuration authority.

## Local Native Workspaces

Format 2 can compose a flat workspace of local projects. For example, a root
manifest can declare a member and use one of its targets:

```toml
format = 2
[project]
name = "application"
[[workspace.members]]
name = "core"
path = "modules/core"
[[targets]]
name = "app"
kind = "executable"
sources = ["main.cpp"]
[[targets.local-uses]]
member = "core"
target = "core"
visibility = "private"
```

Each member owns its own `vix.toml`, source root, language standards and usage
requirements. `uses` refers to targets in the same project; `local-uses` names
a workspace member, or `"."` for the root. Public target names are root names
or `member::target`; internal task IDs remain separate. Building without a
target selects all compiled workspace targets. A selected member target builds
only its dependency closure. Interface requirements propagate through the same
native graph as other local targets. Cycles and unknown references fail before
execution.

`read_native_project` owns the bounded document and its exact SHA-256 identity.
`read_native_project_documents` reads bounded root/member declarations for
metadata consumers such as file watchers, even when compilation inputs are
missing. Member failures can retain partial declarations with issues; those
declarations never constitute an executable graph. The reader neither resolves
target edges nor authenticates source providers.
`load_native_workspace` resolves local members without processes or network.
The returned configuration observations must accompany a subsequently executed
plan; `Engine::build` does this automatically and rechecks all member manifests
before publication. Observations bind each declared root/member directory to
the physical source directory loaded, as well as the manifest's exact bytes.
Replacing an alias with another source tree invalidates the observation even
when the two manifests are identical. Members must remain physically inside
the workspace root.
Loading is bounded to 4,096 members, 100,000 targets, 1,000,000 declared edges,
16 MiB per document and 64 MiB of aggregate manifest bytes. These are resource
limits, not a performance qualification for graphs at those limits.

The current workspace loader requires package-free projects. Package-bearing
workspaces need a resolved provider contract and are rejected explicitly;
ordinary non-workspace package projects retain their provider path. Nested
workspaces are not yet supported. Workspace target and test names cannot
contain `::`. These interfaces do not establish source authenticity.
Resolved graph providers must normalize all local workspace edges into
`resolvedUses`; the planner rejects retained `localUses` rather than discarding
unresolved requirements. The workspace loader preserves the original declarations
in `projects` and returns normalized edges in `targets`.

## Native Test Registration

Format 2 test registrations can provide literal arguments and child-only
environment overrides:

```toml
[[tests]]
name = "consumer"
target = "consumer-tests"
arguments = ["--mode", "with spaces", ""]
environment = { TEST_DATA = "fixtures", EMPTY_VALUE = "" }
timeout-ms = 10000
expected-exit-code = 0
```

Arguments are passed individually without shell expansion. Environment values
replace inherited child values without modifying the parent process; a present
empty variable remains present. Names use ASCII letters, digits and underscores,
start with a letter or underscore, and must be unique ignoring ASCII case.
Arguments, names and values cannot contain NUL. Format 2 registration names are
unique within each project. Workspace qualification preserves all registration data.
Format 1 retains its existing `name` and `target` contract.

The common model owns this data; frontends execute it through Engine's existing
structured tasks and child-process environment. Explicit sanitizer environment
values, including empty values, take precedence over frontend defaults. These
fields do not change compilation or linkage identities.

Run registrations can specify a literal host-side prefix, for example
`runner = ["python3", "tests/harness.py"]`. The invocation is the prefix,
the actual built target path, then `arguments`. An absent or empty prefix
runs the executable directly. Runner lookup and argument passing use the
existing process provider and the registration's working directory and child
environment; parsing does not run or discover a tool. `NativeTestInvocation.hpp`
provides `make_native_test_arguments` for independent frontends using the same
model. Runner lists are limited to 256 entries, 64 KiB per entry and 1 MiB total.
The first entry must name a program, and entries cannot contain NUL.

Exit expectations and time limits apply to the runner process. A harness owns
its policy for invoking and reporting its child target; a runner's status alone
does not prove that child executed. Compile-fail registrations cannot use a
runner. The CLI currently rejects runners with sanitizer modes because runner
instrumentation and report provenance have not been established; it does not
silently drop the requested instrumentation or classify arbitrary runner output
as corroborated sanitizer evidence. Declaring an emulator here does not qualify
a cross toolchain or target platform.

Tests of existing host tools can instead declare a nonempty literal `command`
array and omit `target`, for example `command = ["python3", "-B", "tests/check.py"]`.
This is mutually exclusive with `target` and `runner`, and uses the same limits,
environment, exit, timeout and scheduling policies as other run tests. Arguments
follow the command prefix without shell expansion. Paths are relative to the
owning project's working directory, including for workspace members. Declared
`artifact-arguments` build and bind only the requested target dependencies. A
command without artifact dependencies needs no compiler and does not acquire
packages or build unrelated targets. Parsing never executes the command. Host
commands do not establish sanitizer instrumentation or report provenance.

`expected-exit-code` defaults to zero and accepts an exact portable status from
0 to 255. A reported signal or expired time limit never satisfies a numeric
expectation. Task and test observations retain the actual process status; the
aggregate result reflects whether the declared expectation was met. A status
does not establish its semantic cause.

Run registrations can declare `skip-exit-code = 77` and `run-serial = true`.
The skip code must be a portable normal status distinct from the expected exit.
It has no implicit default: an undeclared exit 77 fails like any other
unexpected status. A reported signal, timeout, failed launch or incomplete
observation cannot establish a skip. Skipped tests retain their actual status
and evidence and are counted separately from passes and failures. A native
invocation in which every selected run test skips returns 77, rather than
claiming a passing suite. Other exit expectations remain unchanged.

Serial registrations execute alone within their selected invocation.
`make_native_test_dependencies` supplies bounded declaration-order barriers for
Engine's existing scheduler; independent registrations between barriers can
still run in parallel. It does not add a second executor. Neither policy
applies to compile-pass or compile-fail checks. CMake compatibility projection
supports direct ordinary skip observation and serial registrations; combining
a skip with an environment proxy or an exact nonzero expectation requires the
native backend because those CMake adapters cannot preserve normal exits and
signals distinctly.

An optional `when = { os = ["linux"], architecture = ["x86_64"] }` declares
test eligibility for the invocation's execution platform. The pure
`select_native_tests` API requires those platform facts explicitly. The CLI's
native test invocation uses its current execution host by default. An explicit
cross target supplies the logical test platform, consistently with target source
selection and test inventories. Foreign run registrations still require a declared
host runner; compiler checks do not execute target artifacts. This condition does
not select a runner, enable direct cross execution or qualify an emulator. `--list` lists declarations
without executing or probing a compiler. Excluded declarations are reported as
not run, without fabricated process observations. If every selected declaration
is ineligible, the invocation returns 77. The CMake compatibility projection
requires the native backend for these execution-host predicates.

Repository qualification fixtures that require explicit foreign-tool path
macros return status 77 when those inputs were not supplied. This means the
fixture did not run; it does not qualify a backend. Existing CMake invocations
continue to supply their configured paths. Native consumers can supply the same
string-literal definitions through the selected target's compiler arguments.
For example, an Engine request can explicitly select the native workspace even
while the repository retains its transitional root CMake file:

```cpp
vix::engine::NativeBuildRequest request;
request.projectRoot = "/path/to/vix";
request.target = "engine::native-foreign-emission-tests";
request.profile = "release";
request.controls.compilerArguments = {
    R"(-DVIX_ENGINE_TEST_FOREIGN_CLANG="/path/to/clang++")"};
auto result = vix::engine::Engine{}.build(request);
```

Run the reported artifact to execute that configuration, or build and execute
it through Engine's public APIs. These temporary arguments do not persist into
a later `vix test` request. The unconfigured native test remains reported as
skipped. Mandatory qualification must provide the required inputs and verify
the actual fixture result; a skip is not a successful qualification.

Android qualification registrations use `--native-toolchain` in place of their
first directory argument. The fixture binds the explicitly provided
`VIX_ENGINE_TEST_ANDROID_TOOLCHAIN` environment value to that argument, retaining
the original prefix, mode and option order. Missing configuration returns 77;
an invalid supplied directory still reaches the fixture's validation and fails.
Direct directory arguments, including existing CMake invocations, are unchanged.
No discovery, provisioning or download is performed by this argument binding.

`timeout-ms` is a nonnegative signed 64-bit millisecond value representable by
the platform duration. Zero or omission means unlimited execution. Engine polls
a steady clock after process creation and uses its existing owned-process
retirement and bounded output-draining policy. This is not a real-time deadline.
Expiration is distinct from caller cancellation, retains partial-output flags,
and fails even if the child handles retirement and exits with its expected code.
Time-limited tasks require Engine's built-in process provider. Reports from
custom task executors retain backend-reported provenance.

The CLI's CMake compatibility bridge uses CTest's time limit for ordinary tests and a generated
CMake script for exact nonzero expectations. The script observes the program
directly; environment setup occurs outside that observation so a signal cannot
be mistaken for an expected numeric failure.

## Test Artifact Arguments

Format 2 run registrations can reference already built target artifacts:

```toml
[[tests]]
name = "fixture-consumer"
target = "test-app"
arguments = ["--fixture", "literal suffix"]
artifact-arguments = [{ position = 1, target = "fixture" }]
```

Positions are zero-based in the final program argument list, excluding its
executable and runner prefix. Each position is distinct; literal arguments fill
the remaining positions in their declared order. The example passes
`--fixture`, the produced fixture path, then `literal suffix`. At most 256
artifact references are supported per registration. Interface targets and host
tools cannot supply target artifacts. Compiler checks have no program argv.

References name targets in the registration's owning source project. The native
CLI test adapter constructs their combined build roots using Engine, binds the
verified published paths, then schedules tests through the existing executor.
No consumer runs after a failed preparation. Workspace references retain their
owning member. Imported libraries can supply verified file paths; they do not
become executable programs. A warm invocation still runs the selected tests,
without unnecessary compilation or linkage.

Independent frontends use `resolve_native_test_invocation(registration,
executable, artifacts)` with a map of artifacts built through Engine. It returns
owned literal argv or a binding issue, without filesystem reads or execution.
Bound UTF-8 paths are limited to 64 KiB each and 1 MiB per artifact-argument set.
No partial argv is returned when binding fails. The original `make_native_test_arguments` remains available for registrations
without artifact references and explicitly rejects unresolved ones. External
CMake projects are unchanged; the native-to-CMake compatibility projection
rejects artifact arguments instead of silently discarding them.

## Native Features

Format 2 supports a finite, explicitly selected feature graph:

```toml
[project]
name = "application"
features = ["network"]

[[features]]
name = "tasks"

[[features]]
name = "network"
requires = ["tasks"]
conflicts = ["offline"]

[[features]]
name = "offline"

[[targets]]
name = "network"
kind = "static"
requires-features = ["network"]
sources = ["network.cpp"]

[[targets]]
name = "app"
kind = "executable"
sources = ["main.cpp"]

[[targets.feature-uses]]
target = "network"
visibility = "private"
requires-features = ["network"]
```

Only names in `project.features` and their transitive `requires` closure are
enabled. Feature definitions do not enable themselves. Conflicts are enforced
if either enabled feature declares them. Undefined names, duplicate references,
self-conflicts, dependency cycles (including disabled branches), unknown fields,
and wrong types fail explicitly. Names are unique ASCII identifiers of 1 to 128
bytes using letters, digits, `_`, and `-`. There are at most 256 features per
project, 256 entries per feature list, and 256 feature uses per target.

All names in a target's `requires-features` must be enabled. Disabled targets
and their registered tests are absent from the effective build graph; their
sources, templates, compilation and link inputs are not prepared. Their existing
artifacts are preserved but do not make the targets available. Unconditional
edges to disabled targets fail instead of silently substituting another target.
Conditional uses are appended after unconditional uses, in declaration order,
and participate in the existing visibility, cycle, toolchain, cache, and
successful-link contracts. No expression language or process runs during this
configuration.

A `targets.feature-uses` entry can also declare `excludes-features = ["tls"]`.
It is selected only when none of those features are enabled, including features
enabled transitively by `requires`. When both lists are supplied, all required
features must be enabled and all excluded features must be disabled. At least
one list must be nonempty; unknown, duplicate, contradictory or oversized lists
are rejected. This permits complementary interface usage policies, such as an
explicit `HAS_TLS=1` or `HAS_TLS=0`, without redefining macros or linking a
disabled backend. It does not change package acquisition or dependency trust.

`NativeFeatures.hpp` exposes owned, independent configuration results and pure
validation. Keep the parsed declarations if another selection will be configured
later; returned projects are projections, not replacements for the source
manifest. Configure these declarations before low-level target/language resolution;
unconfigured conditional edges are rejected. The result records the sorted enabled closure. Each workspace member
and each locked native package retains its own feature selection. Root features
do not implicitly enable member/package features. An export referencing a
disabled native target is invalid. Public package identity and all declared
package dependencies retain their existing lock and integrity requirements;
features do not prune unconditional package declarations or change resolution.
The current frontend selection is the manifest's `project.features`, without
an additional command-line or environment override.

A workspace can explicitly select a member's features without editing its
manifest:

```toml
[[workspace.members]]
name = "core"
path = "modules/core"
features = ["tls"]
```

Omitting `features` preserves the member's declared `project.features`.
`features = []` explicitly selects none. A provided list replaces the member's
selection, then its own `requires` closure and conflicts apply. Names belong to
the member's catalog, independently of the root's feature names. An override
requires that member's manifest format 2; legacy members remain supported when
no override is supplied. Member selections use the same identifier, duplicate,
and 256-name limits. Unknown or conflicting selections identify the root member
configuration that supplied them. Original member manifests remain unchanged,
and a separate invocation rooted at the member uses its own declared selection.
Both root/member document identities remain bound through native publication.

A member can itself be conditional on the declaring workspace's features:

```toml
[[workspace.members]]
name = "network"
path = "modules/network"
requires-features = ["network"]
```

All listed root features must be enabled. An absent or empty list is
unconditional. Member conditions are checked against the root catalog, while
the member's optional `features` override still belongs to its own catalog.
Inactive members do not enter the resolved graph or its configuration inputs;
their directories and manifests need not exist. Their declared paths must
remain inside the workspace, including existing symlink resolutions. Active
edges to an inactive member fail resolution rather than being dropped. Enabling
the member loads and validates its actual manifest and normal dependency closure.
The declaration reader used by input watchers remains separate: it preserves
all raw member declarations and may return incomplete metadata for missing
members, which must not be executed as a resolved graph.

Conditional local workspace edges use the same feature selection of their
owning project:

```toml
[[targets.local-uses]]
member = "network"
target = "client"
visibility = "private"
requires-features = ["network"]
```

An absent or empty list retains the existing unconditional local-use contract.
All listed features must be enabled. Selection precedes workspace edge resolution
and does not change member feature selections. Set a member target's
`default-build = false` when it should be compiled only when selected or reached
through such an edge. Members still obey the workspace's declaration, loading,
source validation, and package-provider restrictions.

## Platform Source Groups

Format 2 can add source files when explicit platform predicates match:

```toml
[[targets]]
name = "files"
kind = "static"
sources = ["src/FilesCommon.cpp"]

[[targets.source-groups]]
sources = ["src/FilesWindows.cpp"]
when = { os = ["windows"] }

[[targets.source-groups]]
sources = ["src/FilesPosix.cpp"]
when = { os = ["linux", "macos", "android", "wasi"] }
```

A group requires nonempty sources and at least one predicate. `os` accepts
`linux`, `windows`, `macos`, `android`, and `wasi`. `architecture` accepts
`x86_64`, `aarch64`, `i686`, `arm`, `riscv64`, `wasm32`, and `wasm64`;
`arm64` is an input alias for `aarch64`. Values on one axis are alternatives;
different axes must both match. Empty explicit lists, unknown values, duplicate
values, unknown fields, and conditions outside format 2 are rejected. There
are at most 256 groups per target. Source groups and platform usage requirements
also accept `triple = ["wasm32-wasip2"]`: 1 to 16 distinct compiler-target
spellings, each at most 256 ASCII bytes. Matching uses the same nominal
equivalence as Engine's selected-tool validation: one conventional vendor token
(`unknown`, `none`, `pc`, `apple` or `w64`) may be omitted. CPU variants, OS
versions, ABI, Android API and WASI environment remain significant. Equivalent
entries are duplicates; `wasm32-wasip2` also matches `wasm32-unknown-wasip2`.
This spelling equivalence does not establish SDK/runtime compatibility. A generic
`os = ["wasi"]` is insufficient to select a Preview 2-only implementation.

Android source groups and platform usage requirements may additionally declare
`when = { os = ["android"], android-api-min = 21 }`. The positive unsigned API
minimum requires exactly the Android OS condition. It compares the supplied
Android API fact, derived from an explicit compiler target's API suffix; a
missing level remains unknown. The selected compiler must still match the
request, and SDK/runtime input validation remains mandatory. This predicate
neither provisions nor authenticates an SDK and does not qualify a device.

Unconditional sources come first, followed by matched groups in declaration
order. Source order remains significant. A path cannot occur unconditionally
and conditionally, or in groups whose predicates overlap. Mutually exclusive
groups can reuse a logical source path. All declarations must remain inside
their source root, including symlink containment; inactive groups do not require
their source files to exist. A selected compiled target must still have at least
one active source. Interface and imported targets cannot declare source groups.

Language selection, standards, object keys, dependency tracking, library
production, and successful-link evidence use the effective source list. Inactive
C++ sources do not force a C++ compiler for a C-only closure. Members preserve
their own source roots and language defaults. Compiler-check targets must select
at most one translation unit on every described platform, and exactly one on
the platform actually checked.

`NativeSourceSelection.hpp` provides pure selection against a supplied
`NativeSourcePlatform`, without files, processes, or terminal output. Unknown
required facts produce an incomplete-selection error; they are not guessed.
A known exclusion on another axis suffices to exclude a group. The host helper
uses Engine's canonical platform identity, including distinct Android and WASI
identities. Compiler triples require toolchain resolution; the identity decoder
is not a triple parser. `native_source_platform_from_compiler_target` preserves
the supplied triple in the returned facts. An Engine request with triple-based
conditions must provide `targetTriple` when the required fact is not otherwise
available; Engine verifies the selected compiler against that assertion before
execution. Workspace loading accepts the same explicit platform for source-path
checks. Declared facts alone do not authenticate a compiler, SDK or source tree.
During build graph loading, conditional-source presence checks are deferred
until the planner knows each target's host or target role. Every declared path
still undergoes syntax and containment checks. Selected inputs must exist as
regular files before compilation, including dependencies of host generators.
Standalone path-validation APIs retain their strict selected-platform default.

Ordinary native builds apply their verified host platform. An explicit Engine
cross request applies the selected target compiler's platform instead. Source
selection alone does not establish platform execution support. Explicit Windows, macOS,
Android, and WASI contexts can be analyzed independently; executing native builds
on those platforms still requires their toolchain qualification. These source
groups support OS, architecture and nominal target-triple predicates, without
profile, compiler-family, inferred ABI or expression evaluation. Generator
conditions retain their OS/architecture contract; they do not accept `triple`.

## Compilation Tests

Format 2 can register syntax-only compiler checks. Declare exactly one source
on a nondefault executable target, so an intentionally rejected source does
not enter an ordinary default build:

```toml
[[targets]]
name = "reject-invalid-type"
kind = "executable"
default-build = false
sources = ["tests/invalid-type.cpp"]

[[tests]]
name = "reject-invalid-type"
kind = "compile-fail"
target = "reject-invalid-type"
expected-diagnostic = "specific compiler error message"
timeout-ms = 5000
```

`Engine::check_native_compile_test(request, registrationName)` runs the check
without a CLI. Workspace test names use the same member qualification as target
names. The request must not also select a target. The target consumes the usual
language, include, definition, SDK, and transitive compilation requirements.
Program `arguments` are not compiler options and are rejected for these checks.

A passing check requires an actually started compiler, an ordinary nonzero exit,
complete process evidence, and a parsed source error whose message contains the
literal `expected-diagnostic` substring. Omit `expected-exit-code` to accept any
ordinary status from 1 through 255, or specify an exact positive status. An
explicit zero is invalid. Source excerpts and startup errors without a source
location do not satisfy the predicate. Signals, timeouts, failed observation,
and cancellation do not pass. Diagnostic locations may be virtual; matching
does not read the named file. The compiler is the explicitly selected trusted
tool, not arbitrary program output.

Each check executes afresh using Engine's owned process provider; custom task
executors are not accepted. It produces neither an object nor a linked artifact
and never caches a previous passing result. Actual compiler status, evidence,
and diagnostics remain available in the structured result, including the
expected compiler error on success. A source changed after planning invalidates
the plan. Successful ordinary dependencies still use normal publication rules.

Use `kind = "compile-pass"` for positive checks, including header usability and
no-exceptions configurations. Select one source on a nondefault compiled target
(`executable`, `static`, or `shared`). A main function is unnecessary: the check
compiles an actual temporary object without linking or archiving the target.
For example:

```toml
[[targets]]
name = "check-headers"
kind = "static"
default-build = false
sources = ["tests/check-headers.cpp"]
compile = { private = { exceptions = false, rtti = false } }

[[tests]]
name = "check-headers"
kind = "compile-pass"
target = "check-headers"
```

Positive checks require compiler exit zero; nonzero `expected-exit-code`,
`expected-diagnostic`, program arguments and runners are invalid. Warnings
remain available and follow the target's compilation policy. A successful exit
alone is insufficient: Engine validates the produced object, dependency file,
source observations and configuration before discarding the temporary outputs.
Checked objects are never published or admitted to the object cache, and every
invocation executes its compiler. Existing ordinary artifacts are preserved.
Dependencies continue to use ordinary build and publication rules.

The CLI runs compiler checks during test preparation, then executes runnable
tests with their existing parallel policy. A failed check counts as a test
failure; `--fail-fast` stops preparation before runnable tests. Successful checks
show their expected acceptance or rejection without printing compiler errors by default;
verbose output retains the original evidence. The CMake compatibility bridge
does not implement format-2 compiler checks. `default-build=false` also permits
ordinary targets to be built only when selected explicitly or as dependencies.

## Configured Headers

Format 2 can declare deterministic header templates on a target:

```toml
[[targets]]
name = "configuration"
kind = "interface"

[[targets.configured-headers]]
input = "configuration.hpp.in"
output = "my-library/configuration.hpp"
visibility = "interface"
values = { LIBRARY_VERSION = "1.2.3" }
```

A consumer uses `configuration` through the usual target dependency. The
configured include root follows the declared `private`, `public`, or `interface`
visibility and is searched after that target's ordinary include directories.
Only selected target closures are configured. Inputs remain project-relative
source files, including within a workspace member. Outputs remain in that
build context, outside the source directories. A normalized output path must
end in `.h`, `.hpp`, `.hh`, `.hxx`, or `.inc`; traversal, reserved Windows device
names, and nonportable components are rejected.

Templates replace `@NAME@` from explicitly declared string values. `@@` emits
one literal `@`. Keys are ASCII identifiers of 1 to 128 bytes. Unknown valid
placeholders fail. Replacement values are not expanded recursively. Other
bytes, including LF/CRLF, UTF-8, `${...}`, and compiler generator-expression-like
text, are preserved. No escaping or source-language validation is implied:
the declaration author supplies the exact intended header bytes. Values may be
unused. There are no implicit environment inputs, expressions, scripts, network
requests, or platform probes. This is header configuration, not a general
external generator or host-tool execution interface.

Each template is limited to 1 MiB, each output to 8 MiB. A declaration has at
most 256 values, at most 64 KiB per value and 1 MiB in total, without NUL. There
are at most 256 headers per target and 4096 per selected plan. A preparation
retains at most 16 MiB of distinct template string storage (including spare
capacity) and emits at most 64 MiB of
configured data. Repeated template references reuse the same observed bytes
within the operation. These limits fail explicitly.

Engine binds template and generated-output content to the plan, rechecks it
through execution and artifact publication, and exposes output paths and write
observations through `NativeBuildPlan::configuredHeaders`. It writes complete
data through the existing temporary-file and replacement mechanism, refuses
symlink destinations, and leaves an identical output untouched. Interrupted
writes cannot expose a partial final header. Retiring a failed operation does
not delete another operation's files. Imports cannot refer into the generated
output tree owned by the same context.

No persistent trust is inferred from timestamps or file sizes. A new operation
checks source and generated bytes again. An unchanged build performs no header
write or compilation. After external corruption, Engine may regenerate its own
build data and conservatively rebuild under existing include-search and
freshness guards; subsequent unchanged builds perform no work. This regeneration
does not repair package objects or upstream sources. Projects without configured
headers or sources perform no template or generated-file reads.

## Configured Sources

Format 2 also supports deterministic translation units from the same bounded
byte-template mechanism used for configured headers:

```toml
[[targets]]
name = "generated-core"
kind = "static"

[[targets.configured-sources]]
input = "templates/value.cpp.in"
output = "generated/value.cpp"
values = { VALUE = "41" }
```

A locally compiled target may contain ordinary sources, configured sources, or
both. Each configured source has `input`, `output` and optional literal `values`;
unknown fields are rejected. Its output uses `.c`, `.cc`, `.cpp`, `.cxx` or `.C`.
The normal language inference, explicit target language, standards, compilation
requirements and linker-driver selection apply. Configured sources are private
translation units, without header visibility or propagation to consumers.
Interface and imported targets cannot compile them.

Inputs remain project-relative source templates. Outputs live under the target's
owned build tree, independently of configured header directories. They are not
written into project sources. Only selected targets are prepared; ordinary
manifest path and source-availability validation still applies to declarations.
Workspace and package targets retain their owning template roots. Relative
includes use the generated file's directory and declared include requirements.
There is no implicit execution, environment substitution or download.

The header and source preparer shares its template storage, atomic replacement,
symlink checks and content observations. Each target supports at most 256
configured sources; one plan prepares at most 4096 configured files and 64 MiB
of output in total, including headers. Existing per-template, value and rendered
output limits also apply. Byte-identical outputs are not rewritten. All template
and output observations are checked before execution and publication.

Generated source directories use bounded name/type observations in compile
command identities. An atomic replacement of a source does not alone change its
include namespace; its actual bytes and dependency bytes still determine cache
validity. New quoted-include candidates invalidate that namespace. Unreadable,
changing or excessive namespaces fail closed (4096 entries and a 4 MiB record
budget per observed directory). Ordinary source directory policy is unchanged.
No timestamps are restored to obtain a cache hit.

Compiler checks can use a single configured source. The CLI watches declared
source templates in `vix dev`, including filenames without a C/C++ extension.
The CMake compatibility bridge rejects configured sources explicitly.
External generators and host-tool builds are separate capabilities; this
mechanism performs only deterministic template substitution.

## Resolved Generated-File Tasks

The low-level Engine task API supports owned generated-file sets. For example,
with a generator executable that accepts an input and a header output path:

```cpp
#include <vix/engine/Engine.hpp>

const auto root = std::filesystem::absolute(".");
auto recipe = std::make_shared<vix::engine::GeneratedFilesTask>();
recipe->stateRoot = root / "build/generation/header";
recipe->inputs = {{root / "schema.txt"}};
recipe->outputs = {"generated.hpp"};

vix::engine::BuildTask task;
task.id = "generate:header";
task.kind = vix::engine::BuildTaskKind::Generate;
task.workingDirectory = root;
task.inheritEnvironment = false;
task.command = {"my-generator", "{input:0}", "{output:0}"};
task.generation = recipe;
vix::engine::Options options;
options.tasks = {task};
auto result = vix::engine::Engine{}.execute(options);
```

The ordinary task scheduler resolves `deps`, detects cycles and runs independent
generators in parallel. A `GeneratedFileInput` can instead name a `producer` task
and its declared `output`; the producer must be a direct dependency. Whole argv
entries `{input:N}`, `{output:N}` and `{output-root}` bind file paths without a
shell. Other arguments remain literal. Recipes are immutable during execution.
`isolatedWorkingDirectory` can run the child in a private operation workspace,
with a contained `workingSubdirectory`, while retaining the logical source/tool
resolution anchor. Intermediate workspace files are cleaned with the operation.
The child receives only the explicitly supplied environment and closed stdin;
normal exit zero, complete process evidence and a complete output set are required.
Existing process cancellation and time limits apply. Generation opts into finite
owned group/job completion, including descendants that close their output pipes.
Incomplete retirement refuses publication; descendants that deliberately escape
OS ownership remain outside this non-sandboxed contract.
Custom task executors cannot certify these results.

Each result's `generatedFiles` owns structured file identities, a content-identified
result-directory reference and fresh input observations. Tool bytes, resolved
locations, ordered arguments, input contents, generated dependencies, working
directory, explicit environment and configuration participate in the generation
identity. Compatible tool observations share the existing bounded fingerprint
session within one scheduling operation; post-execution gates use fresh sessions.
Every cache read verifies the output bytes. Returns to an earlier
input state can reuse its verified result. Regeneration that produces identical
bytes and executable modes preserves the result path, avoiding path-induced
consumer invalidation.

Processes write declared outputs into an operation-owned staging directory.
Regular files and their declared parent directories are supported; symlinks,
hardlinks, special files and undeclared outputs are rejected. Complete sets
are published before their atomic success receipt. A failed or interrupted
operation does not certify partial data or overwrite a different valid set.
Concurrent operations own separate staging directories and can admit identical
complete content safely. Cleanup removes only the current operation's staging
data. An ungraceful process termination may leave unreferenced staging data;
it is never accepted as a successful result.

The limits per task are 256 inputs/outputs/argv/environment entries, 1 MiB of
declaration text, 64 MiB of distinct resolved tool/input bytes, 64 MiB of dependency output bytes, 64 MiB of output
bytes, 4096 output-tree entries and portable relative output names of at most
1024 bytes. Reads use bounded streaming hashes. These tasks are not a sandbox:
the selected program retains the caller's OS permissions. Authors must declare
all relevant source, tool and runtime inputs; Engine cannot infer arbitrary
hidden files, network use or nondeterminism inside an external program.
The legacy CMake graph adapter and graph-file format reject these recipes
instead of silently discarding their publication and provenance contracts.

## Typed Compile Requirements

Format 2 supports `compile` groups on targets. For example:

```toml
[[targets]]
name = "library"
kind = "static"
sources = ["library.cpp"]
compile = { private = { warnings = "strict", warnings-as-errors = true }, public = { exceptions = false } }
```

`exceptions` and `rtti` are optional booleans for C++ sources. `pic` requests
`-fPIC` when true; false leaves the driver's defaults. Static/shared targets
request PIC by default. Private/public options apply to the target's sources;
public/interface requirements propagate to consumers. Interface-only options
do not affect the owner's sources. Contradictory explicit ABI/PIC requirements fail
planning rather than depending on traversal order. C sources ignore C++-only
requirements and do not receive RTTI/exception compiler flags.

`warnings` accepts `default`, `strict`, or `omit`. The last omits Vix's default warning groups;
it does not suppress the compiler's own diagnostics. Strict mode additionally
enables conversion, shadowing, unused-parameter, non-virtual-destructor (C++),
and pedantic warnings. GNU-compatible strict commands also enable full format
checking with `-Wformat=2`. MSVC strict mode uses `/W4` plus `/w14242`, `/w14254`,
`/w14263`, `/w14264`, `/w14265`, `/w14365` and `/w44100`; virtual-function
categories apply only to C++. This selects the declared semantic categories;
`/Wall` remains available explicitly through `warning-options.msvc`.
`warnings-as-errors` explicitly requests `-Werror`/`-Wno-error` or `/WX`/`/WX-`;
source attributes, pragmas and category-specific policies retain
their compiler-defined semantics. Warning policies can be shared explicitly
through interface targets. Inherited policies combine deterministically
(strict before default before omit, fatal before nonfatal). The consumer's
own public policy overrides inherited policy; its private policy has final
local priority without changing exports. Warnings remain nonfatal by default.

Additional enabling warnings can be declared without introducing opaque driver
arguments:

```toml
compile = { private = { warning-options = { gnu = ["-Wcast-align"], msvc = ["/we4242"] } } }
system-includes = { public = ["third_party/provider/include"] }
```

`warning-options` selects the observed GNU-compatible or MSVC dialect. Each
list, including the effective inherited list, is limited to 64 distinct scalar
options. GNU lists accept enabling `-W...` names; MSVC lists accept `/Wall`,
`/w1NNNN` through `/w4NNNN`, and `/weNNNN`. Suppression, forwarding, response
files and other driver controls are rejected. The selected compiler determines
which warning names exist and preserves its diagnostics for unsupported names.
These additions apply to both C and C++
sources of the target; choose names supported by its declared languages.
Public/interface additions accumulate in deterministic dependency order,
without duplicate flags. Flags for the other dialect are not passed to a tool.

`system-includes` has the same private/public/interface visibility and contained
source-path contract as `includes`. The explicit directory `.` denotes the owning
project root in either table; source-file declarations still require file paths.
GNU-compatible commands use `-isystem`;
MSVC uses `/external:I` and `/external:W0`. A directory declared both ways is
treated as system, consistent with compiler search classification. This is a
diagnostic treatment for explicitly identified third-party headers; it does not
exclude their bytes or namespaces from dependency tracking. GNU commands retain
`-MD`, and MSVC retains `/sourceDependencies`. Owned sources and ordinary include
directories keep their normal warning policy. System paths can also occur in
platform requirement groups. Neither field causes execution during parsing.

Format 2 compile scopes also accept `msvc-runtime = "dynamic"`,
`"dynamic-debug"`, `"static"`, or `"static-debug"`. These are exact CRT
constraints (`/MD`, `/MDd`, `/MT`, `/MTd`) for both C and C++, independent of
optimization profile. Omission retains the profile's default. Public/interface
CRT requirements propagate like other ABI constraints; contradictions are
rejected. GNU-dialect commands reject this MSVC-only requirement. Explicit
compiler/SDK options and appended `_CL_` options cannot silently override a
conflicting declared requirement. This semantic contract does not establish
that the selected Windows SDK or CRT is installed, and does not remove the
remaining high-level Windows backend admission restrictions.

`NativeBuildPlan::compileRequirements` retains resolved requirements even on
cache-only plans. SDK C++ mode flags participate in constraint checking. SDK
compile-option lists accept recognized scalar usage flags; response files,
include/search/definition operands, plugins, driver escapes and profile
overrides are rejected. Use the resolved include/definition fields and native
declarations instead of unobserved compiler inputs. Unknown extensions require
an explicit input/policy contract. These rules concern the native Engine
backend; external CMake projects retain their own configuration authority.

## Interprocedural Optimization

Format 2 compiled executable, static and shared targets can opt into IPO/LTO:

```toml
[[targets]]
name = "core"
kind = "static"
sources = ["core.cpp"]
interprocedural-optimization = true
```

The optional boolean is local to the target's compilation. `false` explicitly
requests non-LTO compilation; omission retains the existing compiler defaults.
Interface and imported targets cannot declare it. IPO does not change the
selected profile, language standard, sanitizer or warning policy.

A finite profile table can select different policies without changing the
existing boolean form:

```toml
interprocedural-optimization = { debug = false, release = true }
```

Only `debug` and `release` are accepted, with at least one boolean entry. A
missing profile retains the compiler default; explicit `false` remains an
opt-out. Selection uses the target or host build's own profile before planning,
including transitive static-library link requirements. Debug and Release keep
independent contexts. Programmatic models cannot combine the common boolean
with a profile table. This is declarative profile selection, not TOML execution.

The current Linux GCC/Clang backend passes `-flto` during opted-in compilation
and the links that consume its static archives, including transitive archive
operands. It does not pass compiler flags to the archiver. Select a compatible
archiver with the existing `AR` override when the toolchain requires one. An
IPO shared library satisfies its private IPO requirements at its own link;
those requirements do not automatically propagate to its consumers.
An explicit consumer disable, or an incompatible final `LDFLAGS` disable,
fails planning rather than silently discarding a required link capability.
SDK link options participate in the same checks before the final caller
`LDFLAGS` override. Supported raw LTO link options retain their existing order
and cache identity. Distinct SDK tool-search/linker selections receive distinct
observations even when they use the same compiler driver.

Engine observes bounded compiler-owned driver traces without executing printed
commands. It verifies the selected frontend, reported LTO plugins/backends,
linker and IPO archiver as file inputs, binding their exact bytes and resolved
locations into the affected compilation/link identities. These observations
share a bounded fingerprint session only within planning, then use fresh
observations after execution before output publication. Ordinary non-LTO builds
also observe driver-reported frontend choices before reusing compiler metadata,
and bind stage-specific execution tools to compilation cache keys. Preprocessing
and compiler assembly do not require an object-stage assembler. Reported GCC
specs and Clang configuration files are bounded to 4 MiB each, 32 MiB together,
and 64 files; execution-tool observations are bounded to 64 selected paths per
query. Program identities reuse the existing executable content fingerprint and
planning session, rather than adding a second persistent tool cache. Failed
or incomplete tool observation produces an explicit toolchain diagnostic.
The contract covers observed
tool files; it does not claim an exhaustive closure of every dynamically loaded
system library, source-dependent custom driver dispatch, transient search-path
choices, or an arbitrary wrapper's hidden dependencies. Missing,
incomplete, malformed, interrupted or excessive tool evidence fails explicitly.
Query outputs use an operation-owned temporary directory, and no compiler
query is allowed to publish an artifact into the project.

Existing object-cache and successful-link receipts remain authoritative for
artifact reuse, including returns to an earlier cached source state and
retries after failed links. The CLI uses the same native implementation.
External CMake projects retain their own IPO configuration; the legacy native
to CMake compatibility bridge rejects this declaration instead of losing it.
Other native platforms and compiler drivers require their own implementation
and qualification before this capability can be claimed there.

## Native Link Options

Native link receipts cover declared target and SDK inputs. `LDFLAGS` may supply
recognized GNU driver/linker tuning options, such as `-fuse-ld=bfd`, `-pthread`,
`-Wl,--as-needed` or `-Wl,-z,relro,-z,now`. File operands, `-L`/`-l` searches,
raw `rpath`/`rpath-link` searches,
response files, linker scripts, plugins and output-mode overrides are rejected
before a cached artifact can be reused. Declare prebuilt static libraries with
`artifact` and `uses` instead. Opaque link extensions require an input-closure
contract and are not supported by this backend. This validation also applies
to consumed SDK link-option lists; library paths belong in resolved SDK inputs.
External CMake projects retain their own option policies.

## Native Assertion Requirements

Format 2 compilation requirements can explicitly enable or disable the initial
standard assertion state for both C and C++:

```toml
[[targets]]
name = "unit-tests"
kind = "executable"
sources = ["tests.cpp"]
compile = { private = { assertions = true } }
```

The GCC/Clang backend applies `-UNDEBUG` after Release profile definitions when
assertions are enabled, or `-DNDEBUG` when they are disabled. Absence preserves
the existing profile behavior. Public/interface requirements propagate like
other semantic compilation constraints; contradictory requirements fail instead
of depending on target traversal order. An explicit `NDEBUG` definition conflicts
with enabled assertions even if its value is zero. Source code remains free to
change its own macro state; this option controls the initial compilation state.
The exact commands remain part of normal object/cache and link-input identities.

Temporary `-c -UNDEBUG` / `-c -DNDEBUG` arguments keep their significant order
and remain scoped to the selected target. They cannot contradict a declared
assertion requirement. Macro spelling checks preserve literal argv while also
recognizing reserved identifiers with whitespace or function-like forms. Distinct
extended identifiers are not mistaken for reserved prefixes. Macro declarators
containing line breaks are rejected because qualified GCC and Clang drivers
interpret command-line name splicing differently; literal arguments are never
rewritten to guess a common meaning. SDK ABI
constraints therefore cannot be bypassed by spelling the ABI macro differently.
The native-to-CMake bridge continues to reject typed compilation requirements
it cannot preserve. Other native toolchain backends must supply their own
assertion-flag mapping; this is not a cross-platform qualification claim.

## Native Path Definitions

Format 2 can supply C/C++ string-literal macros for paths determined by the
native build context:

```toml
[[targets.path-definitions]]
name = "FIXTURE_BINARY"
target = "fixture"
visibility = "private"

[[targets.path-definitions]]
name = "SOURCE_ROOT"
source = "."
visibility = "private"

[[targets.path-definitions]]
name = "SELECTED_COMPILER"
tool = "c++"
visibility = "private"
```

Each entry has exactly one origin: `target`, `source`, or `tool`. Names are
unique macro identifiers, distinct from literal definitions on the same target.
Visibility follows ordinary compilation requirements. UTF-8 path bytes are
quoted as C/C++ string literals; no shell or template expansion occurs.

A target origin names a non-interface target in the declaring source project.
A complete build produces that artifact, without adding linkage or propagating
its compilation requirements. Its path is metadata: changing the producer's
bytes alone does not recompile the consumer. The artifact becomes available
after successful build publication, not while compiling the consumer. Use
explicit generators for data needed during compilation. Intermediate-only
emission retains the complete context's path but does not build metadata-only
producers. Source providers bind these references through
`ResolvedNativeTarget::resolvedArtifactTargets`; Engine checks the owner and
local target identity before using the bindings.

A source origin is `.` or a normalized path contained within the declaring
project, including workspace members. It names a path rather than declaring
file contents as compiler inputs. A tool origin selects the actual `c`, `c++`,
or `archiver` executable in the current host or target build context. Host-tool
references use the host configuration and preserve their producer closure in
generation input identities. External CMake projects keep their own authority;
the native compatibility projection rejects path definitions it cannot preserve.

## Native Artifact Names and Shared Versions

Format 2 keeps logical target identities separate from produced filenames:

```toml
[[targets]]
name = "internal-library"
kind = "shared"
sources = ["library.cpp"]
output-name = "public-api"
library-prefix = ""
shared-version = { version = "1.2.3", abi = "1" }
```

`output-name` is a portable filename stem, independent of workspace qualification
or package target identity. `library-prefix` overrides the backend's library
prefix, including an explicit empty prefix. These declarations require a locally
compiled target; interface and imported targets cannot invent produced filenames.
Targets and all aliases must have distinct destinations. A conflicting explicit
name is rejected instead of being silently renamed. Compiled objects retain
their normal target-specific identities when an output is renamed.

The current Linux ELF backend produces `public-api.so.1.2.3`, with SONAME
`public-api.so.1` and relative aliases `public-api.so.1` and `public-api.so` to
the primary file. `version` and `abi` are explicit canonical decimal identifiers
of one to four components, at most ten digits each. Engine does not infer ABI
compatibility from these declarations. The default Linux prefix remains `lib`.
An executable receives its declared stem directly; an archive retains `.a`.
The final filename is bounded to 255 bytes, with stems/prefixes of at most 128
bytes. Other object formats require their own toolchain naming policy.

Aliases are Engine-owned publication outputs. Their literal relative targets
join the primary bytes and ordered link inputs in the existing success receipt.
A missing or altered alias invalidates the set. Partial or obstructed publication
cannot leave a successful receipt, and a retry reuses valid compiled objects.
Transitive links can consume staged SONAMEs before final publication; runtime
closures can be relocated together without their original build directory.
`NativePlannedArtifact::aliases` exposes the declared alias paths to consumers.
Former version files are not deleted implicitly.

Format 2 targets can require companion artifacts without linking them or
inheriting their compilation requirements:

```toml
artifact-uses = [
  { target = "report-hook", when = { os = ["linux"] } }
]
```

The producer must belong to the same source project and produce a physical
artifact; interface targets cannot be producers. Up to 256 entries are accepted,
with optional `when.os` and `when.architecture` conditions. Active duplicate
producers, unknown targets and dependency cycles are rejected. Conditions use
the executing host platform for host tools and the target platform otherwise.
Final-artifact builds order required producers before consumer publication.
Object-only emission does not build companions. A companion content change
invalidates its own outputs without forcing an unrelated consumer relink.
Published companion identities are checked by the existing input snapshot;
failed or incomplete producers cannot certify a new consumer publication.
Host generator snapshots also include their selected companion closure.
`resolve_native_target_bindings` validates provider-owned artifact references
in resolved graphs; it does not authenticate packages or acquire their sources.

The entire selected host closure reserves its filenames before any preparation
stage executes. Equal local names in different workspace members remain
qualified, and host/target contexts retain independent output namespaces.

Host-tool generation retains both the resolved contents and literal alias
bindings through final publication. Every logical input remains represented in
the generated-file identity. Repeated aliases to the same resolved file share
the 64 MiB distinct-content admission budget; their paths, resolved locations,
content and executable modes are still verified. The independent limits on
input count, declaration bytes and generated outputs remain effective.
The CMake compatibility projection preserves `OUTPUT_NAME`, `PREFIX`, `VERSION`
and `SOVERSION`; external CMake projects retain their own configuration.

## Imported Shared Runtime Closures

Format 2 shared imports declare the runtime loader identity independently of the
source filename. The provider must supply verified local inputs; Engine performs
no package acquisition or system-library discovery:

```toml
[[targets]]
name = "crypto-provider"
kind = "shared"
artifact = "vendor/payload.data"
runtime = { name = "libprovider.so.1", system = ["libc.so.6"] }
```

Windows shared imports pair the COFF import library with its DLL explicitly:

```toml
[[targets]]
name = "provider"
kind = "shared"
artifact = "vendor/provider.lib"
runtime = { name = "provider.dll", file = "vendor/provider.dll", system = ["KERNEL32.dll"] }
```

`runtime.file` is supported only for Windows; both paths follow the same source
ownership policy. The import archive and DLL must match the selected machine.
Known import-library DLL names must match the declaration, and the runtime file
must be a PE DLL. Import metadata is not proof of universal C++ ABI compatibility.
macOS imports use the dylib as `artifact`, with a flat `runtime.name` matching
its `@rpath/` or `@loader_path/` install name. Their declared non-platform
providers must belong to the same transitive closure. Weak Mach-O references
remain recorded as optional evidence rather than mandatory providers.

`inspect_native_runtime` normalizes bounded ELF, Mach-O and PE loader evidence
without opening referenced libraries. `prepare_native_runtime_environment`
composes a child-only search path using the command's explicit overrides and
inheritance policy. Windows uses `PATH`, macOS `DYLD_LIBRARY_PATH`, and ELF hosts
`LD_LIBRARY_PATH`. No global environment is changed. Windows planned artifacts
expose their private imported runtime directories for execution frontends.
Host generators consume those directories through the same process command;
a Windows built host tool also retains the selected host toolchain's `PATH`
unless the generator explicitly overrides it. External generators keep their
existing explicit environment allowlist. These policies do not sandbox a
loader, authenticate system DLLs, or provision missing runtimes.

ELF metadata is bounded to 256 dynamic dependency names and 16 runtime search
paths. Unterminated tables, multiple dynamic segments and inconsistent loader
mappings are rejected before classification or runtime publication. An image
marked `DF_1_PIE` is not classified as an importable shared object, even without
an interpreter segment.

`inspect_elf_dynamic(binary, target, diagnostic)` also provides explicit
Linux/Android target inspection on any build host. Its single portable wire
reader handles ELF32/ELF64 and both byte orders for recognized target machines,
without native `<elf.h>` structures or target execution. The original overload
retains its Linux host ELF64 admission policy. This metadata API does not enable
cross shared imports by itself or establish complete runtime/ABI compatibility.
The caller binds its result to source content and file observations.

The Linux backend and explicitly selected Android targets check the actual
selected architecture, shared-object type, SONAME and `DT_NEEDED` entries. Every non-platform dependency must
belong to this target's declared `uses` closure as an imported shared provider.
Platform dependencies require explicit `runtime.system` declarations from the
backend's finite C/C++ platform-runtime policy. Arbitrary third-party names do
not become system providers. A provider cannot replace a platform runtime or
conflict with another selected provider, SDK runtime or compiled shared target.
Imported search paths must be absent or exactly `$ORIGIN`; absolute paths,
implicit working-directory lookup and undeclared runtime dependencies fail.
Imports depending on pending, locally compiled shared targets are not supported.

Android imports qualify each explicitly declared OS dependency against the
selected SDK's API/ABI-specific shared-library stub, including libraries such as
`libEGL.so`. The stub's ELF architecture, shared type, SONAME, bytes and lookup
bindings are verified and retained through publication. An absent, incompatible
or later-API-only stub fails before compiler/linker execution. At most 256
unique names and 64 MiB of stub contents are observed; no SDK directory inventory
is scanned. SDK stubs are not copied into the consumer's runtime bundle.
`libc++_shared.so` is not an OS dependency: a library needing it declares a
transitive imported provider.
If an import and the selected target driver provide the same runtime SONAME,
their contents must match; a different provider fails before compiler/linker
execution. Compiler-only emission does not materialize an unused runtime closure.
The existing runtime publication bounds and ownership rules apply unchanged.

Each consumer's imported closure is materialized through the existing runtime
publisher under `.vix-runtime/<content-fingerprint>`, with its existing ownership
receipt and directory lock. The source bytes, loader names and complete closure
bind the fingerprint. Sources remain unchanged; copied bytes are checked before
use and retained through execution and final publication. A produced ELF that
needs these libraries must retain the declared relative runtime search path.
Missing owned copies can be materialized again; externally corrupted copies are
reported, not silently trusted or repaired. This is not a loader sandbox: caller
runtime environment overrides and dynamic `dlopen` behavior remain outside this
static dependency contract. Android deployment remains the caller's
responsibility; in particular, Android supports `DT_RUNPATH` from API 24 onward,
so a retained ELF search path is not proof of loader behavior on earlier devices.
No Android target execution is implicit. Host generator cache keys also bind the actual
materialized loader inputs, including those required by transitive host
libraries. Mutation during execution cannot admit a generated result under an
unchanged import-source identity. The platform runtime ABI must be compatible with the
consumer's selected toolchain; no universal binary ABI is promised.

Admission is bounded to 256 selected shared imports, 64 MiB per library and
256 MiB of total imported bytes. Each consumer's ownership document must fit
within the existing runtime publisher's 8192-byte limit. These limits also apply
to verification after execution; an input growing beyond its bound is rejected.
Shared imports require an explicit
`artifact-role="host"` in host-tool closures; target imports never become host
executables implicitly. Unsupported object formats or unresolved platform
runtime contracts are rejected explicitly. External CMake projects
retain their authority; the native-to-CMake compatibility bridge continues to
reject imports it cannot preserve.

## Platform Usage Requirements

Format 2 can select target-wide usage declarations with the same finite `when`
predicates as source groups. These requirements apply to the whole target,
including unconditional and generated sources; they are not per-source flags.

```toml
[[targets]]
name = "transport"
kind = "static"
sources = ["transport.cpp"]

[[targets.platform-requirements]]
when = { os = ["macos"] }
definitions = { private = ["_DARWIN_C_SOURCE"] }

[[targets.platform-requirements]]
when = { os = ["windows"] }
definitions = { private = ["_WIN32_WINNT=0x0600"] }
system = { public = ["ws2_32"] }

[[targets.platform-requirements]]
when = { os = ["linux"], architecture = ["x86_64", "aarch64"] }
includes = { public = ["platform include"] }
compile = { private = { pic = true } }
```

Each of at most 256 groups declares `includes`, `definitions`, `system` or
`compile`, using their existing visibility, path and type contracts. Matching
groups append in declaration order. Conflicting compile requirements fail;
conditions do not introduce an override precedence. Unknown fields, invalid
values and unsafe include paths fail even in inactive branches. An unselected
platform include directory may be absent. All declared paths stay within their
own source root, including workspace members. The selected public/interface
requirements propagate normally and participate in the existing command/cache
identities. Original declarations remain unchanged.

`select_native_requirements` in `NativeSourceSelection.hpp` provides an owned,
pure projection against explicit `NativeSourcePlatform` facts. Unknown required
facts fail rather than using the host. Engine's current executable Linux backend
selects its known host facts; cross-target execution and other native backends
remain toolchain work. The native-to-CMake compatibility bridge rejects these
groups because it cannot preserve their full contract.

## System Requirements

Format 2 targets can declare toolchain-owned capabilities with the same
visibility scopes as other usage requirements:

```toml
[[targets]]
name = "worker"
kind = "static"
sources = ["worker.cpp"]
system = { private = ["threads"] }
```

The declared capabilities are `threads`, `math`, `ws2_32`, `crypt32`,
`advapi32` and `framework:<bundle-name>`. The three Windows names refer to platform libraries; they do not select
user-installed providers. These are neither package identities nor CMake targets. Unknown names and invalid visibility scopes are
rejected. The native Linux GCC/Clang backend supplies `-pthread` to compilation
and linkage for `threads`, and `-lm` only to linkage for `math`. It explicitly
rejects selected Windows capabilities; accepting their declarations does not
implement Windows execution. Use platform conditions to exclude other systems.
Public and interface requirements propagate to
consumers; private requirements affect their owner. A static library's private
link requirements also reach its consumers because archiving cannot satisfy
them. Private shared-library requirements do not leak to consumers. Archive
commands never receive these compiler or linker options.

Frameworks require a macOS target and an available provider in the selected SDK
or the driver's observed framework search paths. Declare them with the same
visibility and platform conditions, for example on the `worker` target above:

```toml
[[targets.platform-requirements]]
when = { os = ["macos"] }
system = { private = ["framework:CoreFoundation"] }
```

Bundle names contain at most 128 ASCII letters, digits, underscores, dots,
pluses or hyphens, beginning with a letter, digit or underscore. They are
names, not paths or raw compiler arguments. Native commands retain separate
`-framework` and name arguments. The selected provider and its SDK reexports
participate in the existing content identity and transactional publication
checks. A change to a static library's private framework relinks its consumer
without recompiling or archiving unchanged inputs. Object-only emission does
not require resolving unused linkage providers.

These declarations do not acquire packages or require an installed Vix SDK.
The CLI's CMake compatibility bridge delegates to `Threads::Threads` from
CMake's `FindThreads` module and supplies `m` for `math` on Unix toolchains;
on Windows the toolchain's CRT supplies the mathematical functions.
These capabilities use the toolchain's platform libraries, not a general
library search or a substitute for declared package dependencies.
Other native platforms still require the portable
toolchain implementation; accepting a manifest does not qualify a backend.

## Prebuilt Native Libraries

In format 2, a static library target can name a project-relative `artifact`
instead of compilation sources:

```toml
[[targets]]
name = "vendor"
kind = "static"
artifact = "vendor/libvendor.a"
includes = { public = ["vendor/include"] }
```

Import declarations always retain path normalization, source-root containment,
and symlink containment checks. Native build preparation defers an import's
availability until it enters the selected target closure. An unavailable unused
archive does not prevent building an independent target or a bootstrap closure;
a selected missing import fails before compilation/linkage can reuse a previous
executable. Merely finding a historical final artifact does not satisfy the import.

`validate_native_project_paths` retains its strict validation contract, including
all declared imports. `validate_native_build_paths` shares that implementation
but defers import availability to native planning. Complete path validation
and locked native package inspection retain the strict contract. The CLI provider
opts into deferred root imports only for the native planning path; its existing
four-argument graph-resolution API remains strict. No content trust is attached
to a deferred import, and its bytes/type/identity are checked before actual use.

The imported archive is an input: Engine never rebuilds or publishes over it.
Format 2 can select an imported location using the existing platform predicates:

```toml
[[targets]]
name = "crypto"
kind = "static"

[[targets.platform-artifacts]]
file = "lib/libcrypto.a"
when = { os = ["linux", "macos", "android"] }

[[targets.platform-artifacts]]
file = "lib/libcrypto.lib"
when = { os = ["windows"] }
```

`platform-artifacts` contains between 1 and 64 alternatives and cannot accompany
`artifact`. Conditions also accept `architecture`, literal `triple` and `android-api-min`,
with the same rules as source groups. Overlapping alternatives are rejected;
exactly one location must match when the imported artifact is required. Parsing
does not inspect the filesystem. All paths must remain inside the owning
project, including inactive alternatives. Only the selected file must exist.
Selection uses the resolved build role: a host tool uses the host's platform,
not the final target's. Host imports still require `artifact-role = "host"`;
this declaration never makes a target binary runnable on the host. Existing
shared-import runtime declarations remain mandatory and are not inferred from
the selected filename. Object-only consumers do not require unused archives.

`NativePlannedArtifact::imported` distinguishes available imports from produced
outputs. Public/interface includes and definitions propagate through the common
target graph; private compilation requirements and compilation standards are
invalid on imports. Their declared dependencies retain normal visibility and
ordered linkage semantics. The default linker-driver requirement is C++.
`language = "c"` explicitly declares that a C++ driver is unnecessary; this is
a provider declaration, not an ABI inference from the archive.

The same content observations and successful-link receipts used for local
objects bind imported inputs. Changes with identical size or restored timestamps
invalidate incompatible outputs. Replacement after planning cannot publish a
new artifact under an old observation. Identical content can reuse an existing
artifact. This does not authenticate a provider; package acquisition, provenance,
integrity and revocation checks remain mandatory in the package frontend.

Imports cannot alias an artifact output owned by the selected native graph.
Both direct paths and symlinks are checked before tasks and again before
publication. A hardlink at a distinct path remains an independent input when
the output directory entry is atomically replaced.

Only self-contained archives are currently supported. Thin archives refer to
external member files and are rejected until their complete input closure is
represented. Shared imports require the explicit runtime closure described
above. There is no implicit search for a system or Registry substitute. The CLI bridge for native projects requiring
CMake-config packages rejects imported inputs explicitly; its publication
contract for those inputs is not qualified.

System usage requirements can declare `dynamic-loader` for the platform's
`dlopen` interface. Linux and Android use `-ldl`; macOS uses libSystem without
an extra library. Windows and WASI reject this capability. The Windows backend
also accepts `user32` and `gdi32`, in addition to `ws2_32`, `crypt32` and
`advapi32`. These are typed toolchain-owned system libraries, not undeclared
package lookups. Requirements follow the existing visibility and ordered static
link closure, and are never passed as compilation or archive options. The
external CMake bridge delegates dynamic-loader linkage to `CMAKE_DL_LIBS`.

## Native Generators and Host Tools

Format 2 declares generators separately from their target consumers. Parsing and
validation do not execute them. A generator is an ordinary Engine graph task;
source bytes are prepared before planning their dependent compilations.

```toml
format = 2
[project]
name = "generated-application"

[[generators]]
name = "schema"
tool = { executable = "python3" }
arguments = ["{input:0}", "{input:1}", "{output:0}"]
inputs = ["tools/header.py", "data/value.txt"]
outputs = ["include/generated.hpp"]
inherit-environment = ["PATH"]
timeout-ms = 5000

[[targets]]
name = "app"
kind = "executable"
sources = ["main.cpp"]
generated-includes = [{ generator = "schema", path = "include", visibility = "private" }]
```

For this example, `tools/header.py` can contain:

```python
from pathlib import Path
import sys

value = int(Path(sys.argv[1]).read_text(encoding="utf-8").strip())
Path(sys.argv[2]).write_bytes(
    f"#pragma once\ninline constexpr int generated_value = {value};\n".encode("utf-8"))
```

The selected target can include `generated.hpp`. Generator scripts, interpreters
and their runtime dependencies remain explicitly selected external tools; this
example does not make Python a requirement of Engine or of native builds.

`inputs` accepts source-relative files or `{ generator = "earlier", output =
"declared-file" }` references. The latter adds a producer dependency.
`depends-on = ["earlier"]` expresses order-only generation dependencies, which
also bind the earlier complete output content. `generated-sources` uses the same
producer/output pair to compile a declared generated C or C++ source. Other
suffixes require an explicit target `language`, so a header cannot accidentally
become a compiler-specific precompiled-header payload. A target's
`generators = ["metadata"]` requests other generated data without adding a
compilation source. One producer can supply several targets. Cycles and duplicate,
overlapping or nonportable output names fail before execution.

Arguments are individual literal argv entries, with only the whole-argument
bindings documented above. Source inputs remain inside their owning project,
including symlink containment, and cannot resolve into Vix build state. A
relative executable with directory components is anchored to its source owner;
an executable name uses the generator's declared `PATH`, with the platform's
normal absent-PATH policy. Absolute executable selections are explicit external
tools. Executable availability is checked only for selected tasks; an unused
external tool is not a source-file requirement. A shebang script is not accepted
as the complete identity of its implicit interpreter: select the interpreter
executable explicitly and declare the script as an input, as above.
`environment = { NAME = "value" }` supplies values; `inherit-environment`
captures named variables, retaining the difference between absence and an empty
value. A name cannot appear in both lists. `working-directory`, when present, is
relative to private operation work data, never a source write directory.
`requires-features` and `when = { os = ["linux"], architecture = ["x86_64"] }`
condition declarations. A selected consumer cannot silently lose its producer.

A tool that writes its result to stdout can bind that stream to one declared
file instead of receiving an output filename:

```toml
arguments = ["--print-header", "{input:0}"]
inputs = ["schema.txt"]
outputs = ["include/generated.hpp"]
stdout-output = "include/generated.hpp"
```

This is an explicit file output, not shell redirection. Exact binary stdout
bytes are written into the operation's owned staging area and are not presented
as diagnostic text. Stderr retains its normal evidence semantics. The file must
match the captured stream before it can be published, even when a tool writes
through `output-root`. The selected file cannot also be passed through an
`{output:N}` argument. Stdout data is bounded to 8 MiB; overflow retires the owned
process and fails the task with a resource diagnostic, rather than becoming a
successful partial output or a user cancellation. The ordinary complete-set,
input revalidation, cache and publication rules still apply. Omitting the field
preserves stdout's existing diagnostic behavior and existing cache keys.

To build a generator from C++ instead, replace its `tool` with:

```toml
# In the generator declaration:
tool = { host-target = "header-generator" }

[[targets]]
name = "header-generator"
kind = "executable"
host-tool = true
sources = ["tools/header-generator.cpp"]
```

For a C++ generator accepting a value file and a header output, set
`arguments = ["{input:0}", "{output:0}"]`, `inputs = ["data/value.txt"]`, and
use this `tools/header-generator.cpp`:

```cpp
#include <fstream>

int main(int argc, char **argv)
{
    if (argc != 3) return 1;
    std::ifstream input(argv[1]);
    int value = 0;
    if (!(input >> value)) return 2;
    std::ofstream output(argv[2], std::ios::binary);
    output << "#pragma once\ninline constexpr int generated_value = " << value << ";\n";
    return output ? 0 : 3;
}
```

`member = "tools"` can
qualify `host-target` with an existing workspace member; `"."` selects the
workspace root, while an omitted member selects the declaring project.
Host tools are built through these references, not as default target artifacts
or executable linkage dependencies. Their normal source-library dependencies
use the same native planner, scheduler, object cache and successful-link
publication as other projects. Generators can prepare inputs of host tools;
the combined graph detects cycles across these responsibilities and workspace
boundaries. Already published generator output evidence is reverified between
explicit scheduling stages rather than replaying earlier producers.

Host builds use their own compiler identity, build-state context and child
environment. Their default profile is Release without target sanitizers;
`NativeBuildRequest::host` supplies explicit compiler/profile/environment
configuration. CLI defaults can select `HOST_CXX`, `HOST_CC`, `HOST_AR` and
validated `HOST_LDFLAGS`. Target `CXX`, `CC`, `AR`, `LDFLAGS` and include-search
variables are not automatically host settings. The common `SOURCE_DATE_EPOCH`
reproducibility setting remains effective, with `HOST_SOURCE_DATE_EPOCH` as an
explicit host override. Source include/definition and
library requirements declared for the tool remain effective. Host source and
dependency observations remain checked through generation and final consumer
publication. Generator identities also bind the produced tool and its declared
native library closure, including shared-library contents. Imported libraries
used by host tools must explicitly declare `artifact-role = "host"`; the
existing default is `"target"`. Host binaries are never inferred from filenames.

Host-tool execution currently supports the Linux host with GCC/Clang. Target
cross builds are selected independently through `NativeBuildRequest::targetTriple`.
Host tools cannot inherit target SDK requirements; a separate verified host SDK
context is not implemented. Other native platforms still require backend
implementation and real platform qualification.
These declarations do not certify those platforms. External CMake projects
retain their own authority; the native-to-CMake compatibility bridge rejects
native generators and host tools instead of discarding their contracts.

## Native Artifact Emission and Temporary Arguments

`NativeBuildRequest::controls.emit` selects compiler results independently of a
frontend. An absent selection retains an ordinary native build. The supported
GCC/Clang backend produces `preprocessed`, `assembly`, `object`, `artifact` and
`dependencies`, `link-map` and `disassembly`. `parse_native_artifact_selection("all")` selects exactly the
first four categories. Comma-separated repetitions are deduplicated in canonical
order. Empty, malformed and unknown categories fail explicitly.

```cpp
#include <vix/engine/Engine.hpp>

int main()
{
    vix::engine::NativeBuildRequest request;
    request.projectRoot = ".";
    request.target = "core";
    request.controls.emit = vix::engine::native::parse_native_artifact_selection(
        "assembly,object").kinds;
    request.controls.compilerArguments = {"-DLOCAL_INSPECTION=1", "-O2"};
    const auto result = vix::engine::Engine{}.build(request);
    if (!result.success()) return result.execution.exitCode ? result.execution.exitCode : 1;
    for (const auto &artifact : result.emittedArtifacts)
    {
        // Consume category, source, target, path, command, producer,
        // profile, toolchain/configuration identities and verified content identity.
        if (artifact.contentIdentity.empty()) return 2;
    }
}
```

Intermediate requests compile only the selected targets; their native
requirements and generated inputs remain effective. They do not archive or link
ordinary target dependencies. A final-artifact request builds its necessary
closure, while exposing only the selected targets' requested categories.
Interface targets have no compilation outputs. Imported targets cannot invent
source-level intermediates. An unsupported category/target combination fails.

Compiler stages use the same native task scheduler, dependency observations,
ObjectCache and publication gates. Cache command identities distinguish `-E`,
`-S` and `-c`; only actual object results enter linkage. An unchanged request
starts no compiler, linker or archiver. The extra content observations and
metadata are requested only by emission, not by an ordinary build. Dependency
emission exposes a compiler-observed `.d` file, with an internally cached
preprocessed result. Assembly is a compiler listing, not proof of the machine
instructions in a linked executable. Objects can contain LTO representations.
The returned size/FNV-1a content identity follows Engine's existing local file
observation contract, not package authentication.
Cached compiler payloads also record the existing FNV-1a identity of their
published object and dependency bytes. A per-entry publication lock protects
those bytes and their receipt from concurrent writers. Matching materializations
reuse the hash computed during the existing byte comparison. Corrupt cache
payloads are rejected before replacing a valid destination. Legacy receipts
without output identities require a new successful compilation; cache keys and
input-fingerprint formats are unchanged. This local derived-artifact check does
not replace cryptographic package verification.

Native compilation also observes the names, file types, symlink bindings and
access permissions of its explicit include search trees, source directories and
`CPATH` / language-specific include environment. These bounded, recursive
namespace identities detect newly preferred headers and negative `__has_include`
queries even when directory timestamps are restored. They do not hash every
header's bytes: opened dependencies retain the common ObjectCache fingerprints.
A coherent planning session shares catalogs between translation units; execution
and publication create fresh observations. Scopes that actually compile also
retain temporary file-identity observations, so a newly discovered header cannot
change during compilation and then certify the wrong cache input identity.
The input identity checked after compilation is carried through publication,
rather than recalculated against potentially different inputs after renaming.

Namespace observations are never persistent metadata trust. Their limits are
1,048,576 entries, 65,536 directory nodes, 64 MiB of charged observations and
4,194,304 traversal visits per phase. Generated directories additionally retain
their existing 4,096-entry and 4 MiB per-directory limits. Unreadable or excessive
search trees fail explicitly; callers should use specific source/include roots.
Engine-owned build state is excluded and cannot be a compiler dependency unless
provided as verified package sources or declared generated inputs. An explicit
standalone output, its ownership receipt and runtime storage are also outputs,
not source inputs; publishing them does not invalidate their own warm build.
Compiler builtin/system search discovery still belongs to toolchain integration;
these observations do not certify unsupported native backends or arbitrary
concurrent filesystem writers.

`disassembly` inspects a successfully published executable or shared library
using `objdump -d` from the selected tool environment. It executes no user
program. An explicit `object,disassembly` selection instead inspects each
selected compilation object without linking or archiving. Cross objects use
a compatible `llvm-objdump` from the compiler directory or selected PATH.
Self-contained native archives and compatible imported static/shared libraries
can also be inspected. Imported bytes retain provider provenance; inspection
does not compile, relink or rewrite the provider's library. Interface targets
have no machine code and are rejected. Its ordinary generated-file task
binds the actual tool and machine-input SHA-256 identities, ordered arguments,
environment and configuration; verified reports are reused without another
inspection. The returned `sourceContentIdentity` identifies those machine bytes.
The compiler's discovered dependency closure is retained through inspection,
including headers first observed during compilation.
Validated runtime-artifact bytes, literal library aliases and the corresponding
successful-publication receipts are also retained and checked after inspection.
A successful inspector cannot certify an altered dependency or link receipt.
Receipts are read as bounded regular files (at most 512 bytes), including when
requalifying missing, malformed or legacy metadata. A changed input or failed
inspection fails the requested build without certifying a report; a previously
successful link can still be reused on retry. Reports use bounded stdout capture
(8 MiB) and a private, verified output set. The tool and declared input set are
limited to 64 MiB together by the existing generated-file task contract.
This is a backend inspection, not a universal disassembler or a claim that a
separate compiler assembly listing represents final executable instructions.

`link-map` invokes the selected executable/shared-library link and exposes the
map from that same operation. Archives, interface libraries and imports have no
map-producing link. A map-only request does not expose the unrequested final
binary and never runs it. The existing success receipt binds the ordered link
inputs, final binary and all associated output bytes. Missing/corrupt maps force
a link from valid objects, not recompilation. Failed/incomplete production never
certifies the set. Before replacing a linked output, publication invalidates the
old receipt; an interrupted or obstructed publication therefore requires a new
successful link on retry. Ordinary links retain their existing receipt format.
Associated output observations are bounded to 64 MiB per file and 64 files;
these admission limits do not sandbox the linker or limit its disk writes.

Temporary compiler/linker arguments require one unambiguous selected target and
never modify its manifest or its dependencies' compilation policies. Arguments
retain their individual argv boundaries and significant order. The selected
owner's directory anchors relative `-I` paths, including workspace members.
Includes participate in normal include-namespace and dependency observations.
Compiler overrides follow profile/default options but cannot contradict required
ABI, sanitizer or native compilation constraints. Supported scalar tuning flags,
warning choices, `-I`, `-D` and `-U` remain explicit. Opaque response files,
plugins, forced includes, raw pipeline/output controls, language/toolchain
replacement and untracked inputs are rejected. Linker arguments apply only to a
selected executable/shared-library link, never an archive. A request with no
link rejects linker arguments. The existing native linker-input restrictions
remain in effect; raw library/search/script inputs are not implicit dependencies.

The CLI translates these same controls:

```sh
vix build app -e all
vix build core -c -DLOCAL_INSPECTION=1 -e object
vix build member::app --emit=preprocessed,assembly
vix build app -r -c -O2 -l -Wl,--as-needed -e artifact
vix build main.cpp -e assembly -o main.s
vix main.cpp -e all
```

Emission never runs the user program. Ordinary `vix main.cpp` retains its run
behavior. External CMake projects retain their own configuration authority and
reject native emission requests.

For a standalone source, a frontend can supply an owned, package-free
`sourceProject` model in the existing request instead of writing a manifest.
The same semantic validation and planner apply. `stateDirectory` explicitly
relocates the build transaction, contexts and toolchain observations; source
paths remain relative to `projectRoot`. In-memory source projects do not acquire
packages or load workspace members. The CLI keeps their state below its existing
script-cache root rather than beside the source file.

An absolute `outputPath` publishes exactly one result of one standalone source
target using the existing directory lock, atomic replacement and output ownership
receipt. It rejects ambiguous output sets, source collisions, unrelated existing
files and externally modified owned files. Text and object outputs preserve their
actual permissions instead of becoming executables. Successful internal build
publication does not certify a failed external publication. Native project
outputs remain in their build contexts; CLI `-o` with emission is a standalone
source operation.

Inherited `CC`, `CXX`, `AR` and relative `PATH` entries are resolved from the
calling process directory before executing project-local commands. Explicit
closed tool environments resolve these selections from the project directory.
An explicitly supplied compiler path continues to belong to the project.

Windows executable lookup reads the Unicode OS environment through
`vix::env::get_native`, then decodes UTF-8 search entries as native paths. It
preserves Unicode directories and does not rely on the CRT's narrow environment
copy. Explicit Windows environment strings use UTF-8. This lookup contract does
not establish complete Windows native-build or SDK support.

## Finite Bootstrap Plans

`<vix/engine/NativeBootstrapPlan.hpp>` exports the compile/archive/link commands
of a successful **complete cold build**, using the ordinary manifest loader,
planner and scheduler. It refuses cache-only or incomplete graphs. Choose a
fresh, isolated `NativeBuildRequest::stateDirectory` for the export build. There
is no second manually maintained project graph.

```cpp
const auto built = vix::engine::Engine{}.build(request);
const auto exported = vix::engine::bootstrap::export_native_plan(built);
if (!exported.plan) {
    // Consume exported.issue; do not publish a partial plan.
}
```

`bootstrap::encode`, `decode`, `read` and `validate` implement format 1. The
length-prefixed representation preserves ordered argument boundaries. Source
and build roots are explicit fragments; `@@` escapes a literal `@`, so compiler
arguments containing `@source@` are not accidentally substituted. Source files,
manifests, observed toolchain files and local include namespaces are verified.
Inherited tool configuration is represented by digests distinguishing absent
and empty values, without copying its values into the plan. Explicit closed
task environments remain explicit build configuration.

The minimal launcher uses the same Engine process, interruption, MSVC response
transport and content-hash implementations, plus native environment access from
Env and its header-only Error dependency. It does not link the full Engine,
Diagnostics, CLI, JSON, HTTP or TLS libraries. It executes a supplied order
sequentially; it has no manifest parser, resolver, scheduler or cache. The
native workspace targets `bootstrap::seed` and `bootstrap::launcher` own their
build closures. The `bootstrap/vix.toml` test registrations bind the resulting
executables through Engine's artifact arguments. Bootstrap plan and MSVC recipe
contracts are registered once in the Engine manifest. Prepared source archives
include Engine-generated Stage 0 entrypoints and recipes; their bootstrap does
not find an installed Vix SDK or invoke CMake.

```sh
vix-seed ./project --profile release -j 2
vix-seed ./project --profile release -j 2 --bootstrap-plan ./candidate.plan
vix-bootstrap ./candidate.plan ./project /absolute/path/to/bootstrap-state
```

Stage 0 requires the plan's host OS/architecture and declared local toolchain
files. Plans are trusted build instructions, not a sandbox or a hermetic
toolchain closure. A launcher invocation always owns a fresh build directory
outside the immutable source root. Inputs are checked before and after tool
execution; all declared outputs must be complete regular files. Machine outputs
use Engine's existing bounded artifact reader and host target facts, including
archive/image distinctions and observed PE/Mach-O image roles. Their byte digests
are rechecked around inspection and before final publication. An atomic
completion receipt binds the plan and every produced output digest only after success.
Failed/interrupted operations have no usable completion receipt and are never
reused on retry. Concurrent invocations have distinct output directories.
Library calls leave process signal policy unchanged by default; the executable
opts into the existing Engine interruption scope. `LaunchOptions::stopRequested`
is borrowed until return and also cancels preflight and publication work.

Limits are explicit: 16 MiB per encoded plan, 262144 aggregate wire fields,
65536 inputs/directories, 16384 steps, 128 KiB per text field, 256 MiB per input
or output file, 2 GiB of input bytes per verification, and 1 MiB of retained
process evidence per invocation. Directory verification shares a budget of
1048576 entries and 64 MiB of names. Output paths reuse Engine's portable
component rules; collisions follow the host's case policy. Parent components in
input locators retain filesystem semantics. Source locators are resolved and
required to remain inside the declared source closure; no lexical cancellation
across symlinks is used to authorize them.
Macro arguments remain literal, including strings resembling source/build roots.
Source-local search paths must be declared by the manifest; format 1 rejects
source-root references supplied by inherited or closed task environments rather
than replaying an old source tree after relocation.

Format 1 admits ordinary host compilation, archives, links and unconditional
associated outputs. Generation/configuration tasks, inspection outputs, aliases,
optional import libraries and bundled runtime closures must first be prepared
in an explicitly verified source closure; they are not silently omitted.
Expected-absent configuration prerequisites are rejected rather than discarded.
These frontend and plan APIs do not by themselves demonstrate a complete Vix
source bootstrap or self-hosting.
