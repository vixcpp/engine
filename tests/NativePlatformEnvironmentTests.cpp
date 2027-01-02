#include "EnvGuard.hpp"
#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/ContentHash.hpp>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <stdexcept>
namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace
{
  void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix platform environment " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim platform environment fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
}
int main()
{
  try
  {
    Root root;
    vix::engine::tests::EnvGuard archiver("AR"); archiver.set((root.path / "unavailable archiver").string());
    const auto identity = [&](std::string_view target) {
      return n::native_compiler_environment_identity((root.path / "unavailable compiler").string(), nullptr,
          root.path, nullptr, nullptr, nullptr, nullptr, target);
    };
    for (const auto *name : {"SDKROOT", "DEVELOPER_DIR", "TOOLCHAINS", "MACOSX_DEPLOYMENT_TARGET",
        "INCLUDE", "LIB", "LIBPATH", "CL", "_CL_", "LINK"})
    {
      vix::engine::tests::EnvGuard setting(name); setting.unset();
      const auto linuxBefore = identity("x86_64-linux-gnu");
      const auto appleBefore = identity("arm64-apple-darwin");
      const auto windowsBefore = identity("x86_64-pc-windows-msvc");
      const auto androidBefore = identity("aarch64-linux-android21");
      setting.set("selected configuration A");
      const bool apple = std::string_view{name} == "SDKROOT" || std::string_view{name} == "DEVELOPER_DIR" ||
          std::string_view{name} == "TOOLCHAINS" || std::string_view{name} == "MACOSX_DEPLOYMENT_TARGET";
      require((identity("arm64-apple-darwin") != appleBefore) == apple, "Apple tool environment scope is incorrect");
      require((identity("x86_64-pc-windows-msvc") != windowsBefore) == !apple, "Windows tool environment scope is incorrect");
      require(identity("x86_64-linux-gnu") == linuxBefore && identity("aarch64-linux-android21") == androidBefore,
          "an unrelated platform environment changed a Linux or Android artifact identity");
      const auto target = apple ? "arm64-apple-darwin" : "x86_64-pc-windows-msvc";
      const auto first = identity(target); setting.set("selected configuration B");
      require(identity(target) != first, "changed tool/SDK environment was omitted from artifact identity");
      setting.set(""); const auto empty = identity(target); setting.unset();
      require(identity(target) != empty, "absent and explicitly empty tool configuration were conflated");
    }
#if defined(__linux__) && defined(VIX_ENGINE_TEST_COMPILER)
    Root project, home;
    vix::engine::tests::EnvGuard selectedHome("HOME"), developer("DEVELOPER_DIR");
    selectedHome.set(home.path.string()); developer.set("unused Apple toolchain A");
    archiver.unset();
    { std::ofstream manifest(project.path / "vix.toml");
      manifest << "format=2\n[project]\nname='platform-environment'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n"; }
    { std::ofstream source(project.path / "main.cpp"); source << "int main(){return 41;}\n"; }
    vix::engine::NativeBuildRequest request; request.jobs = 2; request.projectRoot = project.path;
    request.compiler = VIX_ENGINE_TEST_COMPILER; request.profile = "release";
    const auto initial = vix::engine::Engine{}.build(request);
    require(initial.success() && initial.plan.artifacts.size() == 1, "real platform environment consumer did not build");
    const auto artifact = initial.plan.artifacts.front().path;
    const auto contents = vix::engine::sha256_file(artifact);
    const auto date = fs::last_write_time(artifact);
    developer.set("unused Apple toolchain B");
    const auto warm = vix::engine::Engine{}.build(request);
    require(warm.success() && warm.context.id == initial.context.id && warm.execution.tasksRun == 0 &&
        vix::engine::sha256_file(artifact) == contents && fs::last_write_time(artifact) == date,
        "unrelated Apple selection rebuilt or republished a real Linux consumer");
    vix::engine::process::Command execute; execute.argv = {artifact.string()};
    require(vix::engine::process::execute(execute).exitCode == 41, "real platform environment artifact changed behavior");
#endif
    std::cout << "platform environment identity: Apple/MSVC selectors, mutation, absent/empty and unrelated target isolation passed; Apple/MSVC native execution NOT RUN\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
