#include "NativeQualificationTools.hpp"
#ifndef VIX_ENGINE_TEST_FOREIGN_CLANG
#define VIX_ENGINE_TEST_FOREIGN_CLANG ""
#endif
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/env/Env.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned index = 0; index < 100; ++index)
      {
        const auto next = fs::temp_directory_path() / ("vix foreign emission " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(index));
        if (fs::create_directory(next)) { path = fs::canonical(next); return; }
      }
      throw std::runtime_error("cannot create isolated foreign emission fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  struct Environment
  {
    std::string name; std::optional<std::string> old;
    Environment(std::string key, std::string value) : name(std::move(key))
    { if (const auto previous = vix::env::get(name)) old = previous.value(); require(vix::env::set(name, value).ok(), "cannot set foreign emission environment"); }
    ~Environment() { if (old) (void)vix::env::set(name, *old); else (void)vix::env::unset(name); }
  };
  void write(const fs::path &path, const std::string &bytes)
  { std::ofstream stream(path, std::ios::binary); stream << bytes; require(stream.good(), "foreign emission fixture write failed"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.output << '\n';
    }
    require(result.success(), "foreign intermediate emission failed");
  }
  const n::NativeEmittedArtifact &object(const NativeBuildResult &result)
  {
    const auto found = std::find_if(result.emittedArtifacts.begin(), result.emittedArtifacts.end(), [](const auto &artifact) { return artifact.category == n::NativeArtifactKind::object; });
    require(found != result.emittedArtifacts.end(), "foreign object was not returned"); return *found;
  }
  void format(const fs::path &path, unsigned kind)
  {
    std::array<unsigned char, 32> bytes{};
    std::ifstream input(path, std::ios::binary); input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(input.gcount() == static_cast<std::streamsize>(bytes.size()), "foreign object is incomplete");
    if (kind == 0) require(bytes[0] == 0x64 && bytes[1] == 0x86 && bytes[2] != 0 && path.extension() == ".obj", "COFF emission produced a different object format");
    else if (kind == 1) require(bytes[0] == 0xcf && bytes[1] == 0xfa && bytes[2] == 0xed && bytes[3] == 0xfe && bytes[4] == 12 && bytes[7] == 1 && bytes[12] == 1, "Mach-O emission did not produce an ARM64 object");
    else if (kind == 2) require(bytes[0] == 0x7f && bytes[1] == 'E' && bytes[2] == 'L' && bytes[3] == 'F' && bytes[4] == 2 && bytes[16] == 1 && bytes[18] == 183, "Android emission did not produce a relocatable ARM64 ELF object");
    else require(bytes[0] == 0 && bytes[1] == 'a' && bytes[2] == 's' && bytes[3] == 'm' && bytes[4] == 1, "WASI emission did not produce a WebAssembly object");
    const n::NativeSourcePlatform platform{
        kind == 0 ? n::NativeOperatingSystem::windows : kind == 1 ? n::NativeOperatingSystem::macos :
        kind == 2 ? n::NativeOperatingSystem::android : n::NativeOperatingSystem::wasi,
        kind == 0 ? n::NativeArchitecture::x86_64 : kind == 3 ? n::NativeArchitecture::wasm32 : n::NativeArchitecture::aarch64};
    const auto observed = n::inspect_native_artifact(path);
    require(observed.valid() && n::native_artifact_target_issue(observed, platform).empty(),
        "the common artifact inspector rejected a real cross-compiler output");
  }
  void qualify(const std::string &triple, unsigned kind, const std::string &foreignCompiler)
  {
    Root project, tools;
    const auto cxx = tools.path / (triple + "-clang++");
    const auto c = tools.path / (triple + "-clang");
    fs::create_symlink(foreignCompiler, cxx); fs::create_symlink(foreignCompiler, c);
    {
      Root checks;
      const std::string prefix = "format=2\n[project]\nname='foreign-compiler-check'\n[[targets]]\n"
          "name='check'\nkind='executable'\nsources=['check.cpp']\ndefault-build=false\n"
          "[[tests]]\nname='check'\ntarget='check'\n";
      write(checks.path / "vix.toml", prefix + "kind='compile-fail'\nexpected-diagnostic='FOREIGN_EXPECTED_ERROR'\n");
      write(checks.path / "check.cpp", "#error FOREIGN_EXPECTED_ERROR\n");
      NativeBuildRequest checkRequest;
      checkRequest.projectRoot = checks.path;
      checkRequest.compiler = cxx.string();
      checkRequest.cCompiler = "unused unavailable C compiler";
      checkRequest.targetTriple = triple;
      checkRequest.jobs = 1;
      const auto rejected = Engine{}.check_native_compile_test(checkRequest, "check");
      check(rejected);
      require(rejected.execution.tasksRun == 1 && rejected.plan.artifacts.empty() &&
          rejected.context.toolchain.cxxStandardLibrary == "unknown",
          "foreign compiler check required unused target runtimes or published an artifact");
      write(checks.path / "check.cpp", "int answer(){return 42;}\n");
      const auto acceptedNegative = Engine{}.check_native_compile_test(checkRequest, "check");
      require(!acceptedNegative.success() &&
          acceptedNegative.diagnostic.find("compiler accepted a compile-fail test source") != std::string::npos,
          "foreign compile-fail accepted a source without its required compiler error");
      write(checks.path / "vix.toml", prefix + "kind='compile-pass'\n");
      const auto accepted = Engine{}.check_native_compile_test(checkRequest, "check");
      check(accepted);
      require(accepted.execution.tasksRun == 1 && accepted.plan.artifacts.empty() &&
          std::none_of(accepted.plan.tasks.begin(), accepted.plan.tasks.end(), [](const auto &task) {
            return task.kind == BuildTaskKind::Link || task.kind == BuildTaskKind::Archive;
          }), "foreign compile-pass attempted a final link or archive");
    }
    write(project.path / "value.h", "#define VALUE 41\n");
    write(project.path / "unit.cpp", "#include \"value.h\"\n#ifndef FOREIGN_GROUP\n#error target requirements were not selected\n#endif\nint answer(){return VALUE;}\n");
    write(project.path / "unit.c", "#include \"value.h\"\nint answer(void){return VALUE;}\n");
    const std::string os = kind == 0 ? "windows" : kind == 1 ? "macos" : kind == 2 ? "android" : "wasi";
    write(project.path / "host-only.cpp", "#error host sources were selected for a foreign target\n");
    write(project.path / "vix.toml", "format=2\n[project]\nname='foreign-emission'\n[[targets]]\nname='core'\nkind='static'\n"
        "[[targets.source-groups]]\nsources=['unit.cpp']\nwhen={os=['" + os + "']}\n"
        "[[targets.source-groups]]\nsources=['host-only.cpp']\nwhen={os=['linux']}\n"
        "[[targets.platform-requirements]]\nwhen={os=['" + os + "']}\ndefinitions={private=['FOREIGN_GROUP=1']}\n"
        "[[targets]]\nname='c-core'\nkind='static'\nsources=['unit.c']\ndefault-build=false\n");
    NativeBuildRequest request; request.projectRoot = project.path; request.target = "core"; request.jobs = 2;
    request.compiler = cxx.string(); request.cCompiler = c.string(); request.targetTriple = triple;
    request.controls.emit = n::parse_native_artifact_selection("preprocessed,assembly,object,dependencies").kinds;
    Engine engine;
    auto build = [&] {
      auto result = engine.build(request); check(result);
      require(result.context.toolchain.compilerTarget == triple && result.context.toolchain.cxxStandardLibrary == "unknown",
          "compiler-only probing invented a standard-library or target identity");
      const auto &layout = result.context.toolchain.dataLayout;
      require(layout.valid() && layout.pointerBytes == (kind == 3 ? 4u : 8u) &&
          layout.longBytes == (kind == 0 || kind == 3 ? 4u : 8u) && layout.charBits == 8 && layout.byteOrder == "little",
          "foreign compiler data-layout facts were replaced by host assumptions");
      require(result.emittedArtifacts.size() == 4 && std::all_of(result.plan.tasks.begin(), result.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }),
          "intermediate emission linked or omitted a requested category");
      for (const auto &artifact : result.emittedArtifacts)
        require(fs::is_regular_file(artifact.path) && !artifact.contentIdentity.empty() && artifact.toolchainIdentity.find(triple) != std::string::npos,
            "foreign artifact lacks content or toolchain provenance");
      format(object(result).path, kind); return result;
    };
    const auto first = build(); require(build().execution.tasksRun == 0, "unchanged foreign emission repeated compiler work");
    const auto time = fs::last_write_time(project.path / "value.h");
    write(project.path / "value.h", "#define VALUE 42\n"); fs::last_write_time(project.path / "value.h", time);
    const auto changed = build(); require(object(changed).contentIdentity != object(first).contentIdentity, "restored-time header mutation retained an old foreign object");
    write(project.path / "value.h", "#define VALUE 41\n"); fs::last_write_time(project.path / "value.h", time);
    const auto restored = build(); require(restored.execution.tasksRun == 0 && object(restored).contentIdentity == object(first).contentIdentity,
        "return to old foreign inputs did not restore the verified object cache entry");
    request.profile = "release";
    const auto release = build(); require(release.context.id != first.context.id, "foreign Debug and Release contexts collided");
    require(build().execution.tasksRun == 0, "unchanged foreign Release emission repeated work");
    request.profile = "debug"; require(build().execution.tasksRun == 0, "foreign profile rollback failed to reuse its context");
    request.target = "c-core"; request.compiler = "unused unavailable C++ compiler";
    (void)build(); require(build().execution.tasksRun == 0, "C-only foreign emission required C++ or repeated work");
    request.target = "core"; request.compiler = cxx.string();
    {
      const auto selection = request.controls.emit;
      request.controls.emit = n::parse_native_artifact_selection("object,disassembly").kinds;
      const auto inspected = engine.build(request);
      if (resolve_executable_on_path("llvm-objdump", project.path))
      {
        check(inspected);
        require(inspected.emittedArtifacts.size() == 2 && inspected.plan.artifacts.empty() &&
            std::none_of(inspected.plan.tasks.begin(), inspected.plan.tasks.end(),
                [](const auto &task) { return task.kind == BuildTaskKind::Link || task.kind == BuildTaskKind::Archive; }),
            "cross-object inspection linked an artifact or omitted its requested object");
        const auto report = std::find_if(inspected.emittedArtifacts.begin(), inspected.emittedArtifacts.end(),
            [](const auto &artifact) { return artifact.category == n::NativeArtifactKind::disassembly; });
        require(report != inspected.emittedArtifacts.end() && report->source == object(inspected).path &&
            report->producer.find("llvm-objdump") != std::string::npos && !report->sourceContentIdentity.empty(),
            "cross-object inspection lost machine-input identity or inspector provenance");
        std::ifstream disassembly(report->path);
        const std::string text{std::istreambuf_iterator<char>{disassembly}, {}};
        require(text.find("Disassembly of section") != std::string::npos &&
            (kind == 3 ? text.find("i32.const") != std::string::npos : text.find("\tret") != std::string::npos) &&
            (text.find("41") != std::string::npos || text.find("0x29") != std::string::npos),
            "cross-object report did not contain the compiled constant-return instructions");
        require(engine.build(request).execution.tasksRun == 0, "warm cross-object inspection repeated compiler or inspector work");
      }
      else require(!inspected.success() && inspected.diagnostic.find("llvm-objdump") != std::string::npos,
          "missing cross-format inspector did not produce an explicit tool diagnostic");
      request.environment = n::NativeToolchainEnvironment{{{"PATH", ""}}};
      const auto missingInspector = engine.build(request);
      require(!missingInspector.success() && missingInspector.diagnostic.find("llvm-objdump") != std::string::npos,
          "cross inspection silently substituted a host objdump or claimed an unavailable output");
      request.environment.reset(); request.controls.emit = selection;
    }
    if (kind == 0 || kind == 3)
    {
      request.controls.compilerArguments = {"-fPIC"};
      const auto pic = engine.build(request);
      require(!pic.success() && pic.diagnostic.find("PIC") != std::string::npos, "opaque PIC flags bypassed the target capability check");
      if (kind == 3)
      {
        request.controls.compilerArguments = {"-fexceptions"};
        const auto exceptions = engine.build(request);
        require(!exceptions.success() && exceptions.diagnostic.find("exception runtime") != std::string::npos,
            "an unqualified WASI exception runtime was inferred from compiler flag acceptance");
      }
      request.controls.compilerArguments = {"-pthread"};
      const auto threads = engine.build(request);
      require(!threads.success() && threads.diagnostic.find("thread") != std::string::npos, "unqualified thread flags were silently accepted");
    }
    request.controls.compilerArguments = {"-flto"};
    const auto lto = engine.build(request);
    require(!lto.success() && lto.diagnostic.find("untracked native compiler argument") != std::string::npos, "raw LTO bypassed the existing opaque-input policy");
    request.controls.compilerArguments.clear();
    std::ifstream manifestInput(project.path / "vix.toml");
    const std::string originalManifest{std::istreambuf_iterator<char>{manifestInput}, {}};
    auto withIpo = originalManifest;
    withIpo.insert(withIpo.find("name='core'\n") + std::string{"name='core'\n"}.size(), "interprocedural-optimization=true\n");
    write(project.path / "vix.toml", withIpo);
    const auto typedIpo = engine.build(request);
    if (kind == 2)
    {
      check(typedIpo);
      const auto bitcode = n::inspect_native_artifact(object(typedIpo).path);
      require(bitcode.valid() && bitcode.machines.size() == 1 && bitcode.machines.front().format == n::NativeObjectFormat::llvm_bitcode &&
          !bitcode.machineEvidenceComplete &&
          !object(typedIpo).contentIdentity.empty(), "typed Android IPO did not publish identified LLVM bitcode");
      require(engine.build(request).execution.tasksRun == 0, "unchanged Android IPO object emission repeated compilation");
    }
    else
      require(!typedIpo.success() && typedIpo.diagnostic.find("interprocedural") != std::string::npos,
          "unqualified foreign IPO inputs were accepted");
    write(project.path / "vix.toml", originalManifest);
    request.controls.emit = n::parse_native_artifact_selection("artifact").kinds;
    if (kind == 0)
    {
      const auto unsupported = engine.build(request);
      require(unsupported.execution.status == ExecutionStatus::Unsupported && unsupported.diagnostic.find("intermediate-only") != std::string::npos,
          "an unavailable Windows final-artifact backend was accepted");
    }
    else if (!resolve_executable_on_path("llvm-ar", project.path))
    {
      const auto unavailable = engine.build(request);
      require(!unavailable.success() && unavailable.diagnostic.find("archiver") != std::string::npos,
          "a missing target archiver was silently substituted with host ar");
      std::cout << triple << ": archive production NOT RUN (llvm-ar unavailable)\n";
    }
    else
    {
      const auto archive = [](const NativeBuildResult &result) -> const n::NativeEmittedArtifact & {
        const auto found = std::find_if(result.emittedArtifacts.begin(), result.emittedArtifacts.end(),
            [](const auto &item) { return item.category == n::NativeArtifactKind::artifact; });
        require(found != result.emittedArtifacts.end(), "foreign archive was not returned"); return *found;
      };
      const auto firstArchive = engine.build(request); check(firstArchive);
      const auto information = n::inspect_native_artifact(archive(firstArchive).path);
      require(information.valid() && information.archive && information.machines.size() == 1 &&
          n::native_artifact_target_issue(information, n::native_source_platform_from_compiler_target(triple), true).empty(),
          "foreign static artifact lost its actual member format or architecture");
      require(std::any_of(firstArchive.plan.tasks.begin(), firstArchive.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Archive; }) &&
          std::none_of(firstArchive.plan.tasks.begin(), firstArchive.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Link; }),
          "foreign static publication did not use the existing archive task");
      const auto publishedTime = fs::last_write_time(archive(firstArchive).path);
      request.controls.emit = n::parse_native_artifact_selection("all").kinds;
      const auto all = engine.build(request); check(all);
      require(all.emittedArtifacts.size() == 4 && fs::last_write_time(archive(all).path) == publishedTime,
          "adding compiler inspection outputs unnecessarily republished the foreign archive");
      const auto allWarm = engine.build(request); check(allWarm);
      require(allWarm.execution.tasksRun == 0, "unchanged foreign all emission repeated compiler or archive work");
      request.controls.emit = n::parse_native_artifact_selection("artifact").kinds;
      const auto archiveWarm = engine.build(request); check(archiveWarm);
      require(archiveWarm.execution.tasksRun == 0, "unchanged foreign archive repeated compiler or archiver work");
      write(project.path / "value.h", "#define VALUE 42\n"); fs::last_write_time(project.path / "value.h", time);
      const auto different = engine.build(request); check(different);
      require(archive(different).contentIdentity != archive(firstArchive).contentIdentity,
          "a restored-time mutation left an obsolete foreign archive");
      write(project.path / "value.h", "#define VALUE 41\n"); fs::last_write_time(project.path / "value.h", time);
      const auto rollback = engine.build(request); check(rollback);
      require(archive(rollback).contentIdentity == archive(firstArchive).contentIdentity &&
          std::none_of(rollback.plan.tasks.begin(), rollback.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }) &&
          std::any_of(rollback.plan.tasks.begin(), rollback.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Archive; }),
          "foreign archive rollback did not republish its restored cached object");
      require(engine.build(request).execution.tasksRun == 0, "qualified foreign archive rollback repeated work");
      {
        Root emptySearch;
        auto noArchiver = request;
        noArchiver.environment = n::NativeToolchainEnvironment{{{"PATH", emptySearch.path.string()}}};
        const auto missing = engine.build(noArchiver);
        require(!missing.success() && missing.diagnostic.find("archiver") != std::string::npos,
            "a missing foreign archive tool escaped its closed environment through host ar");
      }
      const auto savedTime = fs::last_write_time(archive(rollback).path);
      {
        Root brokenTools;
        Environment brokenAr("AR", (brokenTools.path / "missing archive tool").string());
        const auto unavailable = engine.build(request);
        require(!unavailable.success() && unavailable.diagnostic.find("archiver") != std::string::npos,
            "an explicitly unavailable AR was replaced by a fallback tool");
        require(fs::last_write_time(archive(rollback).path) == savedTime,
            "failed archiver admission replaced an earlier qualified archive");
      }
      // An imported archive is the provider's immutable file, not an output
      // Engine may rewrite while producing another target's artifacts.
      const auto provided = project.path / "provided archive.a";
      fs::copy_file(archive(rollback).path, provided);
      const auto providedTime = fs::last_write_time(provided);
      auto imported = request; imported.sourceProject = n::NativeProject{};
      imported.sourceProject->format = 2; imported.sourceProject->name = "provided-archive";
      n::NativeTarget provider; provider.name = "provided"; provider.kind = n::TargetKind::static_library;
      provider.artifact = provided.filename().string(); imported.sourceProject->targets.push_back(provider);
      imported.target = "provided";
      const auto reused = engine.build(imported); check(reused);
      require(reused.execution.tasksRun == 0 && archive(reused).path == provided &&
          archive(reused).contentIdentity == archive(rollback).contentIdentity && fs::last_write_time(provided) == providedTime,
          "foreign static import was republished, rewritten or confused with a compiled target");
      if (kind == 1)
      {
        const auto iosSource = project.path / "device source.c", iosObject = project.path / "device.o";
        const auto iosArchive = project.path / "device archive.a";
        write(iosSource, "int device_value(void){return 41;}\n");
        process::Command compile;
        compile.argv = {foreignCompiler, "--target=arm64-apple-ios14.0", "-x", "c", "-c",
            iosSource.string(), "-o", iosObject.string()};
        require(process::execute(compile).success(), "cannot produce actual iOS platform fixture");
        const auto selectedAr = resolve_executable_on_path("llvm-ar", project.path);
        require(selectedAr.has_value(), "the qualified Apple archive tool disappeared");
        process::Command pack; pack.argv = {selectedAr->string(), "rcs", iosArchive.string(), iosObject.string()};
        require(process::execute(pack).success(), "cannot archive actual iOS platform fixture");
        const auto before = sha256_file(iosArchive);
        const auto beforeTime = fs::last_write_time(iosArchive);
        imported.sourceProject->targets.front().artifact = iosArchive.filename().string();
        const auto incompatible = engine.build(imported);
        require(!incompatible.success() && incompatible.execution.tasksRun == 0 &&
            incompatible.diagnostic.find("platform") != std::string::npos,
            "native macOS import admitted an actual iOS archive of the same architecture");
        require(before && sha256_file(iosArchive) == before && fs::last_write_time(iosArchive) == beforeTime,
            "rejected provider archive was repaired or modified");
      }

      if (resolve_executable_on_path("llvm-objdump", project.path))
      {
        request.controls.emit = n::parse_native_artifact_selection("disassembly").kinds;
        const auto inspected = engine.build(request); check(inspected);
        require(inspected.emittedArtifacts.size() == 1 && inspected.emittedArtifacts.front().producer.find("archive") != std::string::npos,
            "foreign archive inspection lost its provenance");
        std::ifstream input(inspected.emittedArtifacts.front().path);
        const std::string text{std::istreambuf_iterator<char>{input}, {}};
        require(text.find("Disassembly of section") != std::string::npos &&
            (text.find("41") != std::string::npos || text.find("0x29") != std::string::npos),
            "foreign archive inspector did not read the published machine code");
        const auto inspectedWarm = engine.build(request); check(inspectedWarm);
        require(inspectedWarm.execution.tasksRun == 0, "unchanged foreign archive inspection repeated work");
      }
      // Executable linkage remains unavailable without its platform SDK/runtime
      // backend. Archive support must not infer that capability.
      auto executable = request;
      executable.controls.emit = n::parse_native_artifact_selection("artifact").kinds;
      executable.sourceProject = n::NativeProject{};
      executable.sourceProject->format = 2; executable.sourceProject->name = "unsupported-link";
      n::NativeTarget target; target.name = "app"; target.kind = n::TargetKind::executable; target.sources = {"unit.c"};
      executable.sourceProject->targets.push_back(target); executable.target = "app";
      const auto unavailable = engine.build(executable);
      const bool expectedCause = kind >= 1 ? unavailable.diagnostic.find("runtime") != std::string::npos ||
          unavailable.diagnostic.find("SDK") != std::string::npos || unavailable.diagnostic.find("linker") != std::string::npos :
          unavailable.diagnostic.find("intermediate-only") != std::string::npos;
      if (unavailable.success() || unavailable.execution.tasksRun != 0 || !expectedCause)
        std::cerr << triple << ": " << unavailable.diagnostic << '\n';
      require(!unavailable.success() && unavailable.execution.tasksRun == 0 && expectedCause,
          "foreign executable was admitted without its required SDK/runtime or failed for an unrelated reason");
    }
    request.controls.emit = n::parse_native_artifact_selection("object").kinds;
    {
      Root sdk; fs::create_directory(sdk.path / "include");
      request.usage.emplace();
      request.usage->prefix = sdk.path;
      const auto rejectedSdk = engine.build(request);
      require(!rejectedSdk.success() && rejectedSdk.diagnostic.find("SDK") != std::string::npos,
          "a host SDK prefix was silently substituted into a foreign compilation");
      request.usage.reset();
    }
    request.diagnosticMode = SanitizerMode::Address;
    const auto instrumented = engine.build(request);
    if (kind == 1)
    {
      // Mach-O compiler instrumentation does not link or qualify a runtime.
      // Phase 4 admits these actual object bytes; final links still require
      // independently observed SDK and sanitizer runtime inputs.
      check(instrumented);
      require(instrumented.plan.artifacts.empty() && instrumented.emittedArtifacts.size() == 1 &&
          std::all_of(instrumented.plan.tasks.begin(), instrumented.plan.tasks.end(), [](const auto &task) {
            return task.kind == BuildTaskKind::Compile;
          }), "foreign compiler instrumentation linked or archived a final artifact");
      const auto &emitted = object(instrumented);
      format(emitted.path, kind);
      require(std::find(emitted.command.begin(), emitted.command.end(), "-fsanitize=address") != emitted.command.end() &&
          !emitted.contentIdentity.empty(), "instrumented object lost its actual command or content provenance");
      const auto cached = engine.build(request); check(cached);
      require(cached.execution.tasksRun == 0, "unchanged instrumented object repeated compilation");
      auto finalLink = request;
      finalLink.controls.emit = n::parse_native_artifact_selection("artifact").kinds;
      finalLink.sourceProject = n::NativeProject{};
      finalLink.sourceProject->format = 2; finalLink.sourceProject->name = "unqualified-instrumented-link";
      n::NativeTarget executable; executable.name = "app"; executable.kind = n::TargetKind::executable;
      executable.sources = {"unit.c"}; finalLink.sourceProject->targets.push_back(executable); finalLink.target = "app";
      const auto unavailable = engine.build(finalLink);
      const bool missingFinalInputs = unavailable.diagnostic.find("SDK") != std::string::npos ||
          unavailable.diagnostic.find("runtime") != std::string::npos || unavailable.diagnostic.find("linker") != std::string::npos;
      if (unavailable.success() || unavailable.execution.tasksRun != 0 || !missingFinalInputs)
        std::cerr << triple << ": " << unavailable.diagnostic << '\n';
      require(!unavailable.success() && unavailable.execution.tasksRun == 0 &&
          missingFinalInputs,
          "compiler-only instrumentation certified an unavailable final SDK/runtime");
    }
    else require(instrumented.execution.status == ExecutionStatus::Unsupported,
        "foreign sanitizer flags were accepted without a qualified target runtime");
  }
}
int main()
{
  const std::string foreignCompiler = std::string_view{VIX_ENGINE_TEST_FOREIGN_CLANG}.empty()
      ? n::native_environment_value(nullptr, "VIX_ENGINE_TEST_FOREIGN_CLANG").value_or("")
      : std::string{VIX_ENGINE_TEST_FOREIGN_CLANG};
  if (!vix::engine::testing::has_tool_configuration({
      {"VIX_ENGINE_TEST_FOREIGN_CLANG", foreignCompiler}})) return 77;

  Root home;
  Environment selectedHome("HOME", home.path.string()), flags("CXXFLAGS", ""), cFlags("CFLAGS", ""), cppFlags("CPPFLAGS", ""), ldFlags("LDFLAGS", ""),
      ar("AR", ""), cp("CPATH", ""), ci("C_INCLUDE_PATH", ""), cxx("CPLUS_INCLUDE_PATH", ""), sdk("VIX_SELECTED_SDK_PREFIX", "");
  qualify("x86_64-pc-windows-msvc", 0, foreignCompiler);
  qualify("arm64-apple-darwin", 1, foreignCompiler);
  qualify("aarch64-unknown-linux-android24", 2, foreignCompiler);
  qualify("wasm32-unknown-wasi", 3, foreignCompiler);
}
