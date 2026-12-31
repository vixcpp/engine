#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/Process.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace fs = std::filesystem;
namespace e = vix::engine;
namespace n = vix::engine::native;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }

  void write(const fs::path &file, std::string_view contents)
  {
    std::ofstream output(file, std::ios::binary);
    output << contents;
    require(output.good(), "cannot write SDK identity fixture");
  }

  void output_is(const fs::path &program, std::string_view expected)
  {
    e::process::Command command;
    command.argv = {program.string()};
    const auto ran = e::process::execute(command);
    require(ran.success() && ran.output == expected, "SDK include selection produced the wrong executable");
  }
}

int main() try
{
  n::detail::CompilerToolQueryDirectory project, sdk;
  require(!project.path.empty() && !sdk.path.empty(), "cannot create isolated SDK fixtures");
  write(project.path / "vix.toml", R"(format=2
[project]
name="sdk-prefix-identity"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
)");
  write(project.path / "main.cpp", R"(#include <cstdio>
#if __has_include(<vix_sdk_identity_value.hpp>)
#include <vix_sdk_identity_value.hpp>
#else
inline constexpr int sdk_value = 41;
#endif
int main(){std::printf("%d\n", sdk_value);}
)");
  e::NativeBuildRequest request;
  request.projectRoot = project.path;
  request.compiler = VIX_ENGINE_TEST_COMPILER;
  request.profile = "release";
  request.target = "app";
  request.jobs = 1;
  e::Engine engine;
  const auto initial = engine.build(request);
  require(initial.success(), initial.diagnostic.c_str());
  const auto program = initial.context.backendDir / "app";
  output_is(program, "41\n");
  n::NativeBuildLock lock(project.path);
  require(lock.valid(), "cannot own SDK identity fixture state");
  const auto plan = [&](const fs::path &prefix)
  {
    return n::plan_native_project(initial.project, project.path, initial.context.backendDir,
        initial.plan.compiler, initial.plan.compilerIdentity, request.profile,
        request.diagnosticMode, request.target, prefix, initial.context.toolchain.libstdcxxAbi,
        std::nullopt, nullptr, nullptr, nullptr, nullptr, nullptr,
        n::NativeBuildRole::target, nullptr, {}, nullptr, &initial.context.toolchain);
  };
  const auto bare = plan({});
  require(bare.valid() && bare.tasks.empty(), "baseline Engine context was not reusable");
  const auto unused = plan(sdk.path);
  require(unused.valid(), "an unused SDK prefix was rejected");
  require(unused.configurationIdentity == bare.configurationIdentity && unused.tasks.empty(),
      "unused SDK prefix changed a build without affecting compiler inputs");
  fs::create_directory(sdk.path / "include");
  write(sdk.path / "include/vix_sdk_identity_value.hpp", "inline constexpr int sdk_value = 42;\n");
  std::string issue;
  require(!n::native_plan_configuration_matches(unused, issue),
      "SDK include creation after planning was not rejected");
  const auto selected = plan(sdk.path);
  require(selected.valid() && !selected.tasks.empty() &&
      selected.configurationIdentity != bare.configurationIdentity,
      "effective SDK include selection did not invalidate compilation");
  const auto command = std::find_if(selected.tasks.begin(), selected.tasks.end(),
      [](const auto &task) { return task.kind == e::BuildTaskKind::Compile; });
  require(command != selected.tasks.end(), "effective SDK include selection did not compile");
  const auto include = (sdk.path / "include").generic_string();
  require(std::find(command->command.begin(), command->command.end(), include) != command->command.end(),
      "SDK include directory was not passed to the compiler");
  e::Options options;
  options.jobs = 1;
  const auto built = engine.execute_native_plan(selected, options);
  require(built.success(), built.diagnostic.c_str());
  output_is(program, "42\n");
  require(plan(sdk.path).tasks.empty(), "unchanged effective SDK inputs rebuilt");
  const auto header = sdk.path / "include/vix_sdk_identity_value.hpp";
  const auto timestamp = fs::last_write_time(header);
  write(header, "inline constexpr int sdk_value = 43;\n");
  fs::last_write_time(header, timestamp);
  const auto changed = plan(sdk.path);
  const auto changedBuild = engine.execute_native_plan(changed, options);
  require(changedBuild.success(), changedBuild.diagnostic.c_str());
  output_is(program, "43\n");
  write(header, "inline constexpr int sdk_value = 42;\n");
  fs::last_write_time(header, timestamp);
  const auto cached = plan(sdk.path);
  require(cached.valid() && !cached.tasks.empty() &&
      std::none_of(cached.tasks.begin(), cached.tasks.end(),
          [](const auto &task) { return task.kind == e::BuildTaskKind::Compile; }),
      "same-size/restored-time SDK header did not restore its cached object");
  const auto cachedBuild = engine.execute_native_plan(cached, options);
  require(cachedBuild.success(), cachedBuild.diagnostic.c_str());
  output_is(program, "42\n");
  const auto restored = plan(sdk.path / "unused-other-prefix");
  require(restored.valid() && restored.configurationIdentity == bare.configurationIdentity,
      "an unused SDK prefix prevented restoration of the original configuration");
  // Removing a search directory also changes the observed dependency set.
  // A conservative recompilation is permitted when the current depfile cannot
  // establish the older set; the resulting executable must still be correct.
  require(!restored.tasks.empty(), "changed cached object bytes failed to invalidate linkage");
  const auto recovered = engine.execute_native_plan(restored, options);
  require(recovered.success(), recovered.diagnostic.c_str());
  output_is(program, "41\n");
  require(plan({}).tasks.empty(), "restored original SDK-free configuration was not reusable");
  std::cout << "Native SDK prefix identity: PASS\n";
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
