#include "NativeQualificationTools.hpp"
#ifndef VIX_ENGINE_TEST_WASI_COMPILER
#define VIX_ENGINE_TEST_WASI_COMPILER ""
#endif
#ifndef VIX_ENGINE_TEST_WASI_LINKER
#define VIX_ENGINE_TEST_WASI_LINKER ""
#endif
#ifndef VIX_ENGINE_TEST_WASI_ARCHIVER
#define VIX_ENGINE_TEST_WASI_ARCHIVER ""
#endif
#include "EnvGuard.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  const std::string configuredWasiCompiler = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_WASI_COMPILER", VIX_ENGINE_TEST_WASI_COMPILER);
  const std::string configuredWasiLinker = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_WASI_LINKER", VIX_ENGINE_TEST_WASI_LINKER);
  const std::string configuredWasiArchiver = vix::engine::testing::configured_tool("VIX_ENGINE_TEST_WASI_ARCHIVER", VIX_ENGINE_TEST_WASI_ARCHIVER);
  void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix WASI native " + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim WASI fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &path, std::string_view bytes)
  { std::ofstream out(path, std::ios::binary); out << bytes; require(out.good(), "cannot write WASI fixture"); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.taskId << ": " << task.output << '\n';
    }
    require(result.success(), "native WASI build failed");
  }
  fs::path module(const NativeBuildResult &result)
  {
    for (const auto &artifact : result.plan.artifacts) if (artifact.target == "app") return artifact.path;
    throw std::runtime_error("WASI module artifact is missing");
  }
}
int main()
{
  if (!vix::engine::testing::has_tool_configuration({
      {"VIX_ENGINE_TEST_WASI_COMPILER", configuredWasiCompiler},
      {"VIX_ENGINE_TEST_WASI_LINKER", configuredWasiLinker},
      {"VIX_ENGINE_TEST_WASI_ARCHIVER", configuredWasiArchiver}})) return 77;

  try
  {
    Root root, tools, home;
    tests::EnvGuard selectedHome("HOME"), cpp("CPPFLAGS"), cxx("CXXFLAGS"), c("CFLAGS"), ld("LDFLAGS"), cp("CPATH"), ci("C_INCLUDE_PATH"), cxxi("CPLUS_INCLUDE_PATH"), ar("AR");
    selectedHome.set(home.path.string()); cpp.set(""); cxx.set(""); c.set(""); ld.set(""); cp.set(""); ci.set(""); cxxi.set(""); ar.set(configuredWasiArchiver);
    const std::string manifest = R"(format=2
[project]
name="wasi-native"
[[targets]]
name="base"
kind="static"
sources=["base.cpp"]
[[targets]]
name="app"
kind="executable"
sources=["entry.c"]
uses={private=["base"]}
)";
    write(root.path / "vix.toml", manifest); write(root.path / "value.h", "#define VALUE 41\n");
    write(root.path / "base.cpp", "#include \"value.h\"\nvolatile int stored=VALUE;extern \"C\" int base(void){return stored;}\n");
    const std::string entry = "int base(void);volatile int result;void _start(void){result=base();}\n";
    write(root.path / "entry.c", entry);
    std::vector<std::string> contexts;
    for (const unsigned bits : {32u, 64u})
    {
      const auto prefix = "wasm" + std::to_string(bits) + "-wasi";
      const auto cCompiler = tools.path / (prefix + "-clang"), compiler = tools.path / (prefix + "-clang++");
      fs::create_symlink(configuredWasiCompiler, cCompiler); fs::create_symlink(configuredWasiCompiler, compiler);
      process::Command query; query.argv = {compiler.string(), "-dumpmachine"};
      const auto target = process::execute(query); require(target.success(), "available Clang cannot report its WASI target");
      std::string triple = target.output; while (!triple.empty() && (triple.back() == '\r' || triple.back() == '\n')) triple.pop_back();
      NativeBuildRequest request; request.projectRoot = root.path; request.compiler = compiler.string(); request.cCompiler = cCompiler.string();
      request.targetTriple = triple; request.target = "app"; request.profile = "release"; request.jobs = 2;
      request.controls.linkerArguments = {"-nostdlib", "-fuse-ld=" + configuredWasiLinker};
      const auto initial = Engine{}.build(request); check(initial); const auto output = module(initial);
      contexts.push_back(initial.context.id);
      const auto machine = n::inspect_native_artifact(output);
      require(output.extension() == ".wasm" && machine.valid() && machine.machineEvidenceComplete && machine.machines.front().pointerBytes == bits / 8,
          "published WASI module lost its actual memory model or filename");
      require(initial.plan.artifacts.size() == 2 && !initial.plan.inputSnapshot.linkerSelections.empty() &&
          std::any_of(initial.plan.inputSnapshot.linkerSelections.begin(), initial.plan.inputSnapshot.linkerSelections.end(), [](const auto &tool) { return tool.selection == configuredWasiLinker && !tool.identity.empty(); }), "WASI archive closure or selected tool inputs were omitted");
      const auto original = sha256_file(output);
      const auto warm = Engine{}.build(request); check(warm); require(warm.execution.tasksRun == 0, "unchanged WASI module repeated compilation/archive/link work");
      auto vendorAlias = request;
      vendorAlias.targetTriple = "wasm" + std::to_string(bits) + "-none-wasi";
      const auto alias = Engine{}.build(vendorAlias); check(alias);
      require(alias.context.id == initial.context.id && alias.execution.tasksRun == 0 && module(alias) == output,
          "a vendor-only target assertion separated compatible WASI contexts or repeated work");
      auto inherited = request; inherited.controls.linkerArguments = {"-fuse-ld=" + configuredWasiLinker};
      ld.set("-nostdlib"); const auto inheritedBuild = Engine{}.build(inherited); check(inheritedBuild);
      const auto inheritedWarm = Engine{}.build(inherited); check(inheritedWarm);
      require(inheritedWarm.execution.tasksRun == 0, "inherited WASI runtime policy repeated work");
      ld.set("");
      const auto date = fs::last_write_time(root.path / "value.h");
      write(root.path / "value.h", "#define VALUE 42\n"); fs::last_write_time(root.path / "value.h", date);
      const auto changed = Engine{}.build(request); check(changed); const auto changedHash = sha256_file(output);
      require(changedHash != original && std::count_if(changed.plan.tasks.begin(), changed.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }) == 1,
          "WASI header invalidation lost contents or recompiled an unrelated C translation unit");
      write(root.path / "value.h", "#define VALUE 41\n"); fs::last_write_time(root.path / "value.h", date);
      write(root.path / "entry.c", "int missing_symbol(void);volatile int result;void _start(void){result=missing_symbol();}\n");
      const auto failed = Engine{}.build(request);
      require(!failed.success() && std::any_of(failed.execution.taskResults.begin(), failed.execution.taskResults.end(), [](const auto &task) {
        return task.taskId == "link:app" && task.exitCode != 0 && task.output.find("undefined symbol") != std::string::npos && task.output.find("missing_symbol") != std::string::npos;
      }) && sha256_file(output) == changedHash, "actual WASI link failure certified or replaced the old module");
      write(root.path / "entry.c", entry);
      const auto restored = Engine{}.build(request); check(restored);
      require(sha256_file(output) == original && std::none_of(restored.plan.tasks.begin(), restored.plan.tasks.end(), [](const auto &task) { return task.kind == BuildTaskKind::Compile; }),
          "WASI cached A/B/A restoration after a failed link left a stale module or recompiled cached objects");
      request.controls.emit = n::parse_native_artifact_selection("all").kinds;
      const auto all = Engine{}.build(request); check(all);
      require(all.emittedArtifacts.size() == 4 && std::all_of(all.emittedArtifacts.begin(), all.emittedArtifacts.end(), [](const auto &artifact) { return artifact.target == "app"; }),
          "WASI --emit all omitted selected outputs or exported dependency intermediates");
      const auto allWarm = Engine{}.build(request); check(allWarm); require(allWarm.execution.tasksRun == 0, "warm WASI emission repeated work");
      request.controls.emit = n::parse_native_artifact_selection("artifact,link-map").kinds;
      const auto mapped = Engine{}.build(request); check(mapped);
      require(std::any_of(mapped.emittedArtifacts.begin(), mapped.emittedArtifacts.end(), [](const auto &artifact) {
        return artifact.category == n::NativeArtifactKind::link_map && fs::file_size(artifact.path) > 0;
      }), "WASI link-map was not published with its module");
      const auto mappedWarm = Engine{}.build(request); check(mappedWarm); require(mappedWarm.execution.tasksRun == 0, "unchanged WASI module/map repeated linkage");
      request.controls.emit.reset(); request.profile = "debug";
      const auto debug = Engine{}.build(request); check(debug); require(debug.context.id != initial.context.id, "WASI profiles collided");
      request.profile = "release"; request.controls.emit = n::parse_native_artifact_selection("artifact,link-map").kinds;
      const auto release = Engine{}.build(request); check(release); require(release.execution.tasksRun == 0, "WASI Release context was lost after Debug");
      auto left = std::async(std::launch::async, [&] { return Engine{}.build(request); });
      auto right = std::async(std::launch::async, [&] { return Engine{}.build(request); });
      const auto l = left.get(), r = right.get(); check(l); check(r);
      require(l.execution.tasksRun == 0 && r.execution.tasksRun == 0, "concurrent compatible WASI builds repeated work");
      auto shared = manifest; shared.replace(shared.find("kind=\"static\""), std::string{"kind=\"static\""}.size(), "kind=\"shared\"");
      write(root.path / "vix.toml", shared);
      const auto rejected = Engine{}.build(request);
      require(!rejected.success() && rejected.execution.tasksRun == 0 && rejected.diagnostic.find("WASI shared") != std::string::npos,
          "unsupported WASI shared-library request was accepted or failed for an unrelated reason");
      write(root.path / "vix.toml", manifest);
      if (bits == 32)
      {
        auto preview2 = request;
        const auto p2c = tools.path / "wasm32-wasip2-clang", p2cxx = tools.path / "wasm32-wasip2-clang++";
        fs::create_symlink(configuredWasiCompiler, p2c); fs::create_symlink(configuredWasiCompiler, p2cxx);
        preview2.compiler = p2cxx.string(); preview2.cCompiler = p2c.string(); query.argv = {p2cxx.string(), "-dumpmachine"};
        const auto p2Target = process::execute(query); require(p2Target.success(), "cannot observe Preview2 fixture target spelling");
        auto p2Triple = p2Target.output; while (!p2Triple.empty() && (p2Triple.back() == '\r' || p2Triple.back() == '\n')) p2Triple.pop_back();
        preview2.targetTriple = p2Triple;
        const auto component = Engine{}.build(preview2);
        require(!component.success() && component.execution.tasksRun == 0 && component.diagnostic.find("Preview2") != std::string::npos,
            "a core-module link was falsely certified as a Preview2 component executable");
      }
    }
    require(contexts[0] != contexts[1], "wasm32 and wasm64 artifact contexts collided");
    std::cout << "WASI native: real runtime-free wasm32/wasm64 C/C++ modules, archives, emit, profiles, cache recovery and concurrency passed; SDK libc/libc++ and target execution NOT RUN\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
