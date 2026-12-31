#include "../src/CompilerToolQueryDirectory.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/NativeDependencyBuild.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeWorkspace.hpp>
namespace e = vix::engine;
namespace n = e::native;
namespace fs = std::filesystem;
void require(bool ok, const std::string &message)
{
  if (!ok)
    throw std::runtime_error(message);
}
void write(const fs::path &path, const std::string &bytes)
{
  fs::create_directories(path.parent_path());
  std::ofstream f(path);
  f << bytes;
  require(f.good(), "fixture write failed");
}
int main(int argc, char **argv)
try
{
  require(argc == 1 || argc == 4 || argc == 5, "supply target C++, C compiler, triple, and optionally a sysroot");
  n::detail::CompilerToolQueryDirectory fixture;
  require(!fixture.path.empty(), "cannot claim fixture");
  const auto library = fixture.path / "library", app = fixture.path / "nested/consumer/app";
  const std::string compiler = argc == 1 ? VIX_ENGINE_TEST_COMPILER : argv[1],
                    cCompiler = argc == 1 ? VIX_ENGINE_TEST_C_COMPILER : argv[2];
  const auto observed = n::native_toolchain_identity(fixture.path, compiler);
  require(!observed.compilerPath.starts_with("unresolved-sha256:"), "selected compiler unavailable");
  const std::string triple = argc == 1 ? observed.compilerTarget : argv[3];
  write(library / "vix.toml",
        "format=2\n[project]\nname='library'\n[[targets]]\nname='core'\nkind='static'\nsources=['core.cpp']\n");
  write(library / "core.cpp", "extern \"C\" int value(){return 42;}\n");
  write(app / "vix.toml",
        "format=2\n[project]\nname='app'\n[[packages]]\nalias='dep'\nsource='registry'\nregistry='vix'\npublisher='"
        "fixture'\nname='library'\nrequirement={exact='1.0.0'}\n[[targets]]\nname='app'\nkind='executable'\nsources=['"
        "main.cpp']\n[[targets.package-uses]]\npackage='dep'\ntarget='core'\nvisibility='private'\n");
  write(app / "main.cpp", "extern \"C\" int value();int main(){return value()-42;}\n");
  const auto root = n::read_native_project(app), dep = n::read_native_project(library);
  require(root.valid() && dep.valid(), "invalid fixture manifest");
  e::NativeBuildRequest request;
  request.projectRoot = app;
  request.compiler = compiler;
  request.cCompiler = cCompiler;
  request.targetTriple = triple;
  request.target = "app";
  request.profile = "release";
  request.jobs = 1;
  request.resolvedManifestIdentity = root.value->manifestIdentity;
  n::ResolvedNativeTarget executable;
  executable.sourceRoot = app;
  executable.localName = executable.buildName = "app";
  executable.projectFormat = 2;
  executable.target = root.value->project.targets.front();
  executable.resolvedUses = {{n::UsageVisibility::private_, "package-core"}};
  n::ResolvedNativeTarget core;
  core.sourceRoot = library;
  core.localName = "core";
  core.buildName = "package-core";
  core.packageNodeId = "verified-library";
  core.projectFormat = 2;
  core.target = dep.value->project.targets.front();
  request.resolvedTargets = {executable, core};
  e::Engine engine;
  const auto direct = engine.build(request);
  require(direct.success(), "ordinary native target build failed: " + direct.diagnostic);
  for (const auto &artifact : direct.plan.artifacts)
  {
    const auto info = n::inspect_native_artifact(artifact.path);
    require(info.valid() && !info.machines.empty() &&
                n::native_artifact_target_issue(info, n::native_source_platform_from_compiler_target(triple),
                                                artifact.kind == n::TargetKind::static_library)
                    .empty(),
            "ordinary target artifact is incompatible");
  }
  std::cout << "ordinary native target build: PASS; no target execution attempted\n";
  const auto prepared =
      e::prepare_native_dependency_libraries(engine, request, {{core.packageNodeId, fixture.path / "shared build"}});
  require(prepared.success(), "dependency preparation failed: " + prepared.diagnostic);
  require(prepared.libraries.size() == 1 && prepared.libraries.front().result.library, "prepared library missing");
  std::cout << "producer standard library facts="
            << prepared.libraries.front().result.library->data().toolchain.cxxStandardLibrary
            << "; consumer=" << direct.context.toolchain.cxxStandardLibrary << '\n';
  request.resolvedTargets = prepared.targets;
  const auto reused = engine.build(request);
  require(reused.success(), "prepared target consumer failed: " + reused.diagnostic);
  const auto warmDependencies =
      e::prepare_native_dependency_libraries(engine, request, {{core.packageNodeId, fixture.path / "shared build"}});
  require(warmDependencies.success(), warmDependencies.diagnostic);
  require(warmDependencies.libraries.front().result.plan.tasks.empty(), "warm cross-target package repeated work");

  if (argc == 5)
  {
    const auto sdkRoot = fs::absolute(argv[4]);
    require(fs::is_directory(sdkRoot), "explicit target sysroot missing");
    const auto relative = sdkRoot.lexically_relative(app);
    require(!relative.empty(), "target sysroot cannot be expressed relative to its consumer");
    request.sysroot = relative;
    const auto sdkPrepared =
        e::prepare_native_dependency_libraries(engine, request, {{core.packageNodeId, fixture.path / "shared build"}});
    require(sdkPrepared.success(), sdkPrepared.diagnostic);
    request.resolvedTargets = sdkPrepared.targets;
    const auto sdkBuild = engine.build(request);
    if (!sdkBuild.success())
    {
      const auto &producer = sdkPrepared.libraries.front().result.library->data().toolchain;
      const auto &consumer = sdkBuild.context.toolchain;
      std::cerr << "toolchain equality: compiler=" << (producer.compilerPath == consumer.compilerPath)
                << " family=" << (producer.compilerFamily == consumer.compilerFamily)
                << " version=" << (producer.compilerVersion == consumer.compilerVersion)
                << " executable=" << (producer.executableContentIdentity == consumer.executableContentIdentity)
                << " macros=" << (producer.predefinedMacrosIdentity == consumer.predefinedMacrosIdentity)
                << " programs=" << (producer.compilerProgramsIdentity == consumer.compilerProgramsIdentity)
                << " layout=" << (producer.dataLayout == consumer.dataLayout)
                << " sysroot=" << (producer.sysroot == consumer.sysroot)
                << " observed-root=" << (producer.observedSysroot == consumer.observedSysroot)
                << " resolved-root=" << (producer.resolvedSysroot == consumer.resolvedSysroot)
                << " standard-library=" << (producer.cxxStandardLibrary == consumer.cxxStandardLibrary)
                << " stdcxx-abi=" << (producer.libstdcxxAbi == consumer.libstdcxxAbi) << '\n';
    }
    require(sdkBuild.success(), "relative target sysroot was not preserved: " + sdkBuild.diagnostic);
    require(sdkPrepared.libraries.front().result.context.toolchain.sysroot == sdkBuild.context.toolchain.sysroot,
            "producer and consumer resolved different logical sysroots");
#ifndef _WIN32
    if (fs::is_directory(sdkRoot / "usr"))
    {
      fs::create_directory_symlink(sdkRoot / "usr", app / "SDK alias");
      request.sysroot = fs::path{"SDK alias"} / "..";
      auto ordinaryRequest = request;
      for (auto &target : ordinaryRequest.resolvedTargets) target.preparedLibrary.reset();
      const auto ordinaryAliased = engine.build(ordinaryRequest);
      require(ordinaryAliased.success(), "ordinary sysroot alias/parent lookup failed: " + ordinaryAliased.diagnostic);
      const auto aliased = e::prepare_native_dependency_libraries(engine, request,
          {{core.packageNodeId, fixture.path / "shared build"}});
      require(aliased.success(), aliased.diagnostic);
      request.resolvedTargets = aliased.targets;
      const auto preserved = engine.build(request);
      require(preserved.success(), "sysroot alias/parent lookup changed meaning: " + preserved.diagnostic);
      require(aliased.libraries.front().result.context.toolchain.sysroot == preserved.context.toolchain.sysroot,
          "sysroot alias/parent observation differs between producer and consumer");
    }
#endif
  }
  std::cout << "native dependency toolchain observations: PASS; no target execution attempted\n";
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
