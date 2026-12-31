#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include "../src/NativeSystemRequirements.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
using namespace vix::engine;
namespace
{
  void platform_system_contract()
  {
    using K = n::SystemRequirementKind;
    using O = n::NativeOperatingSystem;
    const auto parsed = n::parse_native_manifest_text("format=2\n[project]\nname='platform-system'\n"
        "[[targets]]\nname='runtime'\nkind='interface'\nsystem={interface=['dynamic-loader','user32','gdi32']}\n");
    assert(parsed.valid() && n::validate_native_project(*parsed.value).valid());
    assert(parsed.value->targets.front().systemRequirements.size() == 3);
    for (const auto platform : {O::linux_, O::macos, O::android, O::windows, O::wasi})
    {
      const bool supported = platform != O::windows && platform != O::wasi;
      assert(n::detail::native_system_requirement_issue(K::dynamic_loader, platform, false).empty() == supported);
      if (supported)
      {
        std::vector<std::string> options;
        n::detail::append_native_system_link_options({n::UsageVisibility::private_, K::dynamic_loader}, options, platform, false);
        assert(options == (platform == O::macos ? std::vector<std::string>{} : std::vector<std::string>{"-ldl"}));
      }
    }
    std::vector<std::string> options;
    for (const auto kind : {K::windows_sockets, K::windows_crypto, K::windows_advapi, K::windows_user, K::windows_gdi})
    {
      assert(n::detail::native_system_requirement_issue(kind, O::windows, true).empty());
      assert(!n::detail::native_system_requirement_issue(kind, O::linux_, false).empty());
      assert(!n::detail::native_system_requirement_issue(kind, O::windows, false).empty());
      n::detail::append_native_system_link_options({n::UsageVisibility::public_, kind}, options, O::windows, true);
    }
    assert(options == std::vector<std::string>({"ws2_32.lib", "crypt32.lib", "advapi32.lib", "user32.lib", "gdi32.lib"}));
    assert(!n::detail::native_system_requirement_issue(static_cast<K>(999), O::linux_, false).empty());
  }
#if defined(__linux__) || defined(__APPLE__)
  struct TempRoot
  {
    fs::path path;
    TempRoot()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix-native-system-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = candidate; return; }
      }
      throw std::runtime_error("cannot create isolated native system fixture");
    }
    TempRoot(const TempRoot &) = delete;
    TempRoot &operator=(const TempRoot &) = delete;
    ~TempRoot() { std::error_code error; fs::remove_all(path, error); }
  };
  void write(const fs::path &path, std::string_view text)
  { fs::create_directories(path.parent_path()); std::ofstream out(path, std::ios::binary); out << text; assert(out.good()); }
  void check(const NativeBuildResult &built)
  {
    if (!built.success())
    { std::cerr << built.diagnostic << '\n'; for (const auto &task : built.execution.taskResults) std::cerr << task.output; }
    assert(built.success());
  }
  bool threaded(const BuildTask &task)
  { return std::find(task.command.begin(), task.command.end(), "-pthread") != task.command.end(); }
  void sdk_system_requirements(const fs::path &root)
  {
    write(root / "value.c", "int value(void){return 42;}\n");
    write(root / "main.cpp", "#include <vector>\n#ifndef _REENTRANT\n#error SDK thread requirement was lost\n#endif\n"
        "extern \"C\" int value(void);int main(){std::vector<int> v{value()};return v[0]==42?0:1;}\n");
    Engine engine;
    NativeBuildRequest producer; producer.projectRoot = root; producer.profile = "release";
    producer.compiler = VIX_ENGINE_TEST_COMPILER; producer.cCompiler = VIX_ENGINE_TEST_C_COMPILER; producer.jobs = 1;
    n::NativeProject project; project.format = 2; project.name = "sdk-system-producer";
    n::NativeTarget library; library.name = "library"; library.kind = n::TargetKind::static_library; library.sources = {"value.c"};
    project.targets = {library}; producer.sourceProject = project; producer.target = "library";
    const auto built = engine.build(producer); check(built);
    assert(built.plan.artifacts.size() == 1);
    n::NativeSdkUsage usage; usage.prefix = root; usage.fingerprint = "isolated-system-capability-fixture";
    const auto tools = n::native_toolchain_identity(root, VIX_ENGINE_TEST_COMPILER);
    assert(!tools.libstdcxxAbi.empty() && tools.cxxStandardLibrary != "unknown");
    usage.libstdcxxAbi = tools.libstdcxxAbi;
    usage.cxxStandardLibrary = tools.cxxStandardLibrary;
    usage.compilerTarget = tools.compilerTarget;
    usage.targetPlatform = n::native_source_platform_from_compiler_target(tools.compilerTarget);
    n::NativeSdkComponent component; component.name = "Fixture"; component.kind = "static";
    component.library = built.plan.artifacts.front().path;
    component.systemRequirements = {"Threads::Threads", "math", "dynamic-loader"};
    usage.components.emplace(component.name, component);
    n::NativeTarget app; app.name = "app"; app.sources = {"main.cpp"};
    app.sdkRequirements = {{n::UsageVisibility::private_, "Fixture"}};
    project.name = "sdk-system-consumer"; project.targets = {app};
    auto request = producer; request.sourceProject = project; request.target = "app"; request.usage = usage;
    for (const auto *threads : {"Threads::Threads", "threads"})
    {
      request.usage->components.at("Fixture").systemRequirements.front() = threads;
      const auto consumer = engine.build(request); check(consumer);
      for (const auto &task : consumer.plan.tasks)
      {
        if (task.kind == BuildTaskKind::Compile) assert(threaded(task));
        if (task.kind != BuildTaskKind::Link) continue;
        assert(threaded(task));
        assert(std::find(task.command.begin(), task.command.end(), "-lm") != task.command.end());
#ifndef __APPLE__
        assert(std::find(task.command.begin(), task.command.end(), "-ldl") != task.command.end());
#endif
      }
      process::Command run; run.argv = {consumer.plan.artifacts.front().path.string()};
      const auto executed = process::execute(run);
      assert(executed.started && executed.exitCode == 0);
      const auto warm = engine.build(request); check(warm); assert(warm.plan.tasks.empty());
    }
    request.usage->components.at("Fixture").systemRequirements = {"user32"};
    const auto incompatible = engine.build(request);
    assert(!incompatible.success() && incompatible.diagnostic.find("system requirement") != std::string::npos);
  }
  std::size_t count(const NativeBuildResult &built, BuildTaskKind kind)
  { return static_cast<std::size_t>(std::count_if(built.plan.tasks.begin(), built.plan.tasks.end(),
      [&](const auto &task) { return task.kind == kind; })); }
  void run(const NativeBuildResult &built, std::string_view target, std::string_view expected = {})
  {
    const auto found = std::find_if(built.plan.artifacts.begin(), built.plan.artifacts.end(),
        [&](const auto &artifact) { return artifact.target == target; });
    assert(found != built.plan.artifacts.end());
    process::Command command; command.argv = {found->path.string()};
    const auto result = process::execute(command);
    if (!result.success()) std::cerr << result.output;
    assert(result.success() && result.output == expected);
  }
  void private_static_dependency(const fs::path &root)
  {
    write(root / "vix.toml", R"(format=2
[project]
name="private-system"
[[targets]]
name="library"
kind="static"
sources=["value.c"]
system={private=["threads"]}
[[targets]]
name="app"
kind="executable"
sources=["main.c"]
uses={private=["library"]}
[[targets]]
name="plain"
kind="executable"
sources=["plain.c"]
)");
    const std::string original = R"(#include <pthread.h>
#ifndef _REENTRANT
#error the library's private thread compilation requirement is missing
#endif
static void *work(void *result) { *(int *)result=41; return 0; }
int value(void) {
  pthread_t worker; int result=0;
  if(pthread_create(&worker,0,work,&result)!=0) return -1;
  if(pthread_join(worker,0)!=0) return -2;
  return result;
}
)";
    write(root / "value.c", original);
    write(root / "main.c", "#include <stdio.h>\n#ifdef _REENTRANT\n#error private requirement leaked\n#endif\nint value(void);int main(void){printf(\"%d\\n\",value());}\n");
    write(root / "plain.c", "#ifdef _REENTRANT\n#error sibling requirement leaked\n#endif\nint main(void){return 0;}\n");
    NativeBuildRequest request;
    request.projectRoot = root; request.profile = "release"; request.compiler = "/missing-unused-cxx";
    request.cCompiler = VIX_ENGINE_TEST_C_COMPILER; request.jobs = 1;
    Engine engine;
    const auto first = engine.build(request); check(first); run(first, "app", "41\n"); run(first, "plain");
    assert(count(first, BuildTaskKind::Compile) == 3 && count(first, BuildTaskKind::Archive) == 1);
    for (const auto &task : first.plan.tasks)
    {
      if (task.kind == BuildTaskKind::Compile) assert(threaded(task) == (task.id == "compile:library:0"));
      if (task.kind == BuildTaskKind::Link) assert(threaded(task) == (task.id == "link:app"));
      if (task.kind == BuildTaskKind::Archive) assert(!threaded(task));
    }
    const auto warm = engine.build(request); check(warm); assert(warm.plan.tasks.empty());
    const auto timestamp = fs::last_write_time(root / "value.c");
    auto changed = original; changed.replace(changed.find("=41"), 3, "=42");
    write(root / "value.c", changed); fs::last_write_time(root / "value.c", timestamp);
    const auto second = engine.build(request); check(second); run(second, "app", "42\n");
    assert(count(second, BuildTaskKind::Compile) == 1 && count(second, BuildTaskKind::Archive) == 1 && count(second, BuildTaskKind::Link) == 1);
    write(root / "value.c", original); fs::last_write_time(root / "value.c", timestamp);
    const auto restored = engine.build(request); check(restored); run(restored, "app", "41\n");
    assert(count(restored, BuildTaskKind::Compile) == 0 && count(restored, BuildTaskKind::Archive) == 1 && count(restored, BuildTaskKind::Link) == 1);
    const auto final = engine.build(request); check(final); assert(final.plan.tasks.empty());
  }
  void scoped_cpp_requirements(const fs::path &root)
  {
    const std::string main = R"(#include <thread>
#ifndef _REENTRANT
#error public or interface thread requirement was lost
#endif
int main(){int value=0;std::thread worker([&]{value=42;});worker.join();return value==42?0:1;}
)";
    write(root / "main.cpp", main);
    auto publicMain = "int answer();\n" + main;
    constexpr std::string_view returned = "return value==42?0:1;";
    publicMain.replace(publicMain.find(returned), returned.size(), "return value==42 && answer()==42?0:1;");
    write(root / "public-main.cpp", publicMain);
    write(root / "library.cpp", R"(#include <thread>
#ifndef _REENTRANT
#error public thread requirement is missing for its owner
#endif
int answer(){int value=0;std::thread worker([&]{value=42;});worker.join();return value;}
)");
    write(root / "shared-main.cpp", "#ifdef _REENTRANT\n#error private shared requirement leaked\n#endif\nint answer();int main(){return answer()==42?0:1;}\n");
    write(root / "vix.toml", R"(format=2
[project]
name="scoped-system"
[[targets]]
name="thread-api"
kind="interface"
system={interface=["threads"]}
[[targets]]
name="wire"
kind="interface"
uses={interface=["thread-api"]}
[[targets]]
name="indirect"
kind="executable"
sources=["main.cpp"]
uses={private=["wire"]}
[[targets]]
name="public-library"
kind="static"
sources=["library.cpp"]
system={public=["threads"]}
[[targets]]
name="public-consumer"
kind="executable"
sources=["public-main.cpp"]
uses={private=["public-library"]}
[[targets]]
name="shared-library"
kind="shared"
sources=["library.cpp"]
system={private=["threads"]}
[[targets]]
name="shared-consumer"
kind="executable"
sources=["shared-main.cpp"]
uses={private=["shared-library"]}
)");
    Engine engine;
    NativeBuildRequest request; request.projectRoot = root; request.compiler = VIX_ENGINE_TEST_COMPILER; request.jobs = 1;
    for (const auto *profile : {"debug", "release"})
    {
      request.profile = profile;
      const auto built = engine.build(request); check(built);
      for (const auto *target : {"indirect", "public-consumer", "shared-consumer"}) run(built, target);
      for (const auto &task : built.plan.tasks)
      {
        if (task.kind == BuildTaskKind::Compile || task.kind == BuildTaskKind::Link)
          assert(threaded(task) == (task.id.find("shared-consumer") == std::string::npos));
        if (task.kind == BuildTaskKind::Archive) assert(!threaded(task));
      }
      const auto warm = engine.build(request); check(warm); assert(warm.plan.tasks.empty());
    }
  }
  void math_link_requirements(const fs::path &root)
  {
    const std::string manifest = R"(format=2
[project]
name="math-system"
[[targets]]
name="math-api"
kind="interface"
system={interface=["math"]}
[[targets]]
name="math-wire"
kind="interface"
uses={interface=["math-api"]}
[[targets]]
name="library"
kind="static"
sources=["value.c"]
uses={private=["math-wire"]}
[[targets]]
name="app"
kind="executable"
sources=["main.c"]
uses={private=["library"]}
[[targets]]
name="shared"
kind="shared"
sources=["value.c"]
system={private=["math"]}
[[targets]]
name="shared-consumer"
kind="executable"
sources=["main.c"]
uses={private=["shared"]}
[[targets]]
name="plain"
kind="executable"
sources=["plain.c"]
)";
    write(root / "vix.toml", manifest);
    write(root / "value.c", "#include <math.h>\nvolatile double input=0.5;\nint answer(void){double x=sin(input);return x>0.47&&x<0.49?41:0;}\n");
    write(root / "main.c", "#include <stdio.h>\nint answer(void);int main(void){int result=answer();printf(\"%d\\n\",result);return result==41?0:1;}\n");
    write(root / "plain.c", "int main(void){return 0;}\n");
    NativeBuildRequest request; request.projectRoot = root; request.profile = "release";
    request.compiler = "/missing-unused-cxx"; request.cCompiler = VIX_ENGINE_TEST_C_COMPILER; request.jobs = 1;
    Engine engine;
    const auto built = engine.build(request); check(built);
    run(built, "app", "41\n"); run(built, "shared-consumer", "41\n"); run(built, "plain");
    for (const auto &task : built.plan.tasks)
    {
      const bool linkedMath = std::find(task.command.begin(), task.command.end(), "-lm") != task.command.end();
      assert(linkedMath == (task.id == "link:app" || task.id == "link:shared"));
      assert(!threaded(task));
    }
    const auto warm = engine.build(request); check(warm); assert(warm.plan.tasks.empty());
    // Removing an explicit link requirement must invalidate the receipt even
    // though every source and cached object remains byte-for-byte unchanged.
    auto removed = manifest;
    removed.replace(removed.find("system={interface=[\"math\"]}"), std::string{"system={interface=[\"math\"]}"}.size(), "");
    write(root / "vix.toml", removed);
    request.target = "app";
    const auto failed = engine.build(request);
    assert(!failed.success() && count(failed, BuildTaskKind::Compile) == 0 && count(failed, BuildTaskKind::Link) == 1);
    assert(std::any_of(failed.execution.taskResults.begin(), failed.execution.taskResults.end(), [](const auto &task) {
      return task.output.find("sin") != std::string::npos && task.output.find("undefined") != std::string::npos;
    }));
    write(root / "vix.toml", manifest);
    const auto recovered = engine.build(request); check(recovered); run(recovered, "app", "41\n");
    assert(recovered.plan.tasks.empty());
  }
  void dynamic_loader_dependency(const fs::path &root)
  {
    write(root / "vix.toml", R"(format=2
[project]
name="dynamic-loader-system"
[[targets]]
name="library"
kind="static"
sources=["value.c"]
system={private=["dynamic-loader"]}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["library"]}
)");
    write(root / "value.c", "#include <dlfcn.h>\nint value(void){void*h=dlopen(0,RTLD_NOW);if(!h)return -1;return dlclose(h)==0?41:-2;}\n");
    write(root / "main.cpp", "extern \"C\" int value(void);int main(){return value()==41?0:1;}\n");
    NativeBuildRequest request; request.projectRoot = root; request.profile = "release"; request.jobs = 1;
    request.compiler = VIX_ENGINE_TEST_COMPILER; request.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
    Engine engine; const auto built = engine.build(request); check(built); run(built, "app");
    for (const auto &task : built.plan.tasks)
    {
      const bool libraryOption = std::find(task.command.begin(), task.command.end(), "-ldl") != task.command.end();
#ifdef __APPLE__
      assert(!libraryOption);
#else
      assert(libraryOption == (task.kind == BuildTaskKind::Link));
#endif
    }
    const auto warm = engine.build(request); check(warm); assert(warm.plan.tasks.empty());
  }
#endif
}
int main()
{
  platform_system_contract();
#if defined(__linux__) || defined(__APPLE__)
  TempRoot temporary;
  private_static_dependency(temporary.path / "private");
  scoped_cpp_requirements(temporary.path / "scoped");
  math_link_requirements(temporary.path / "math");
  dynamic_loader_dependency(temporary.path / "dynamic-loader");
  sdk_system_requirements(temporary.path / "sdk");
#endif
}
