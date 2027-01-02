#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace
{
  void write(const fs::path &file, std::string_view text)
  { std::ofstream output(file); output << text; assert(output.good()); }
  void check(const NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &finding : result.execution.diagnostics)
        for (const auto &note : finding.notes) std::cerr << note << '\n';
      for (const auto &task : result.execution.taskResults) std::cerr << task.output;
    }
    assert(result.success());
  }
}
int main()
{
  const auto base = fs::temp_directory_path() / ("vix-native-usage-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(base);
  for (const auto *directory : {"private", "public", "interface", "use-interface", "sdk-special"})
    fs::create_directories(base / directory);
  for (const auto &[directory, name] : {std::pair{"private", "private.hpp"},
       std::pair{"public", "public.hpp"}, std::pair{"interface", "interface.hpp"},
       std::pair{"use-interface", "use-interface.hpp"}, std::pair{"sdk-special", "sdk.hpp"}})
    write(base / directory / name, "#pragma once\n");
  write(base / "dep.cpp", R"(#include "private.hpp"
#include "public.hpp"
#if !defined(PRIVATE_VALUE) || !defined(PUBLIC_VALUE)
#error own private and public requirements are missing
#endif
#if defined(INTERFACE_VALUE) || defined(INTERFACE_USE) || defined(SDK_CONSUMER) || defined(SDK_FROM_INTERFACE) || defined(_REENTRANT)
#error consumer-only definitions leaked into a shared library
#endif
#if __has_include("interface.hpp") || __has_include("use-interface.hpp") || __has_include("sdk.hpp")
#error consumer-only include directory leaked into a shared library
#endif
int answer(){return 42;}
)");
  write(base / "main.cpp", R"(#include "public.hpp"
#include "interface.hpp"
#include "use-interface.hpp"
#include "sdk.hpp"
#if !defined(PUBLIC_VALUE) || !defined(INTERFACE_VALUE) || !defined(INTERFACE_USE) || !defined(SDK_CONSUMER) || !defined(SDK_FROM_INTERFACE) || !defined(_REENTRANT)
#error transitive public or interface requirement was lost
#endif
#if defined(PRIVATE_VALUE) || __has_include("private.hpp")
#error private requirements leaked into a consumer
#endif
int answer(); int main(){return answer()==42 ? 0 : 1;}
)");
  write(base / "vix.toml", R"(format=1
[project]
name="usage"
[[targets]]
name="iface"
kind="interface"
includes={interface=["use-interface"]}
definitions={interface=["INTERFACE_USE=1"]}
sdk={public=["SdkFromInterface"]}
[[targets]]
name="dep"
kind="shared"
sources=["dep.cpp"]
includes={private=["private"],public=["public"],interface=["interface"]}
definitions={private=["PRIVATE_VALUE=1"],public=["PUBLIC_VALUE=1"],interface=["INTERFACE_VALUE=1"]}
uses={interface=["iface"]}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["dep"]}
)");
  n::NativeSdkUsage usage;
  usage.prefix = base;
  usage.fingerprint = "explicit-local-provider-usage";
  n::NativeSdkComponent consumer;
  consumer.name = "SdkConsumer"; consumer.kind = "interface";
  consumer.definitions = {"SDK_CONSUMER=1"};
  consumer.includes = {base / "sdk-special"};
  consumer.systemRequirements = {"Threads::Threads"};
  usage.components.emplace(consumer.name, consumer);
  consumer.name = "SdkFromInterface";
  consumer.definitions = {"SDK_FROM_INTERFACE=1"};
  consumer.systemRequirements.clear();
  consumer.requiresComponents = {"SdkConsumer"};
  usage.components.emplace(consumer.name, consumer);
  NativeBuildRequest request; request.jobs = 2;
  request.projectRoot = base;
  request.compiler = VIX_ENGINE_TEST_COMPILER;
  request.usage = usage;
  auto built = Engine{}.build(request);
  check(built);
  process::Command program;
  for (const auto &artifact : built.plan.artifacts)
    if (artifact.target == "app") program.argv = {artifact.path.string()};
  assert(program.valid() && process::execute(program).success());
  auto warm = Engine{}.build(request);
  check(warm); assert(warm.plan.tasks.empty());
  usage.components.at("SdkConsumer").linkOptions = {"unobserved-library.a"};
  request.usage = usage;
  const auto unsafeSdk = Engine{}.build(request);
  assert(!unsafeSdk.success() && unsafeSdk.diagnostic.find("resolved SDK component SdkConsumer: unsupported or untracked") != std::string::npos);
  assert(unsafeSdk.execution.taskResults.empty());
  usage.components.at("SdkConsumer").linkOptions.clear();
  for (const bool compile : {false, true})
  {
    auto &options = compile ? usage.components.at("SdkConsumer").compileOptions :
        usage.components.at("SdkConsumer").linkOptions;
    options = {"-fsanitize=thread"};
    request.usage = usage;
    const auto conflict = Engine{}.build(request);
    assert(!conflict.success() && conflict.diagnostic.find("conflicts with the effective diagnostic mode") != std::string::npos);
    assert(conflict.execution.taskResults.empty());
    options.clear();
  }
  usage.components.at("SdkConsumer").compileOptions = {"-std=c++17"};
  request.usage = usage;
  const auto oldStandard = Engine{}.build(request);
  assert(!oldStandard.success() && oldStandard.diagnostic.find("raw language-standard overrides") != std::string::npos);
  assert(oldStandard.execution.taskResults.empty());
  usage.components.at("SdkConsumer").compileOptions.clear();
  request.usage = usage;
  const auto restoredSdk = Engine{}.build(request);
  check(restoredSdk); assert(restoredSdk.plan.tasks.empty());

  // The complete planner, not only target resolution, must handle deep graphs.
  const auto deep = base / "deep";
  fs::create_directories(deep);
  std::string manifest = "format=1\n[project]\nname=\"deep\"\n";
  constexpr unsigned depth = 10000;
  for (unsigned i = 0; i < depth; ++i)
  {
    manifest += "[[targets]]\nname=\"n" + std::to_string(i) + "\"\nkind=\"interface\"\n";
    if (i + 1 != depth) manifest += "uses={interface=[\"n" + std::to_string(i + 1) + "\"]}\n";
  }
  manifest += "[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\nuses={private=[\"n0\"]}\n";
  write(deep / "vix.toml", manifest);
  write(deep / "main.cpp", "int main(){return 0;}\n");
  request.projectRoot = deep;
  request.usage.reset();
  auto deepBuild = Engine{}.build(request);
  check(deepBuild);
  assert(deepBuild.plan.tasks.size() == 2);
  auto deepWarm = Engine{}.build(request);
  check(deepWarm); assert(deepWarm.plan.tasks.empty());
  // Shared DAGs can have exponentially many ordered link paths. Refuse a
  // partial command deterministically instead of exhausting memory or stack.
  const auto expanded = base / "expanded";
  fs::create_directories(expanded);
  std::string diamond = "format=1\n[project]\nname=\"expanded\"\n";
  for (unsigned layer = 0; layer != 18; ++layer)
    for (const auto side : {'a', 'b'})
    {
      diamond += "[[targets]]\nname=\"" + std::string(1, side) + std::to_string(layer) + "\"\nkind=\"interface\"\n";
      if (layer != 17)
        diamond += "uses={interface=[\"a" + std::to_string(layer + 1) + "\",\"b" + std::to_string(layer + 1) + "\"]}\n";
    }
  diamond += "[[targets]]\nname=\"app\"\nkind=\"executable\"\nsources=[\"main.cpp\"]\nuses={private=[\"a0\"]}\n";
  write(expanded / "vix.toml", diamond);
  write(expanded / "main.cpp", "int main(){return 0;}\n");
  request.projectRoot = expanded;
  const auto refused = Engine{}.build(request);
  assert(!refused.success());
  assert(refused.diagnostic.find("link dependency expansion exceeds") != std::string::npos);
  assert(refused.execution.taskResults.empty());
  fs::remove_all(base);
}
