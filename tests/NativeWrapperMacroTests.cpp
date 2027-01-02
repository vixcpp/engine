#include "EnvGuard.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <memory>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace vix::engine;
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
        const auto candidate = fs::temp_directory_path() / ("vix wrapper macros " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated wrapper fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, const std::string &text)
  { std::ofstream out(path, std::ios::binary); out << text; require(out.good(), "cannot write wrapper fixture"); }
  std::string quote(std::string_view value)
  {
    std::string result{"'"};
    for (const auto byte : value) result += byte == '\'' ? "'\"'\"'" : std::string(1, byte);
    return result + "'";
  }
}
int main()
{
  try
  {
    for (const bool cOnlyChange : {false, true})
    {
      Root root, cache;
      tests::EnvGuard home("HOME"); home.set(cache.path.string());
      std::vector<std::unique_ptr<tests::EnvGuard>> clean;
      for (const auto *name : {"CXXFLAGS", "CFLAGS", "CPPFLAGS", "LDFLAGS", "CPATH", "CPLUS_INCLUDE_PATH", "C_INCLUDE_PATH",
          "LIBRARY_PATH", "COMPILER_PATH", "GCC_EXEC_PREFIX", "AR"})
      { auto guard = std::make_unique<tests::EnvGuard>(name); guard->unset(); clean.push_back(std::move(guard)); }
      tests::EnvGuard selected("VIX_NATIVE_WRAPPER_VALUE"); selected.set("41");
      const auto wrapper = root.path / "configured compiler";
      write(wrapper, "#!/bin/sh\nexec " + quote(VIX_ENGINE_TEST_COMPILER) +
          " \"-DWRAPPER_VALUE=${VIX_NATIVE_WRAPPER_VALUE:-41}\" \"$@\"\n");
      fs::permissions(wrapper, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
      write(root.path / "vix.toml", "format=2\n[project]\nname='wrapper-macros'\n[[targets]]\n"
          "name='app'\nkind='executable'\nsources=['main.cpp']\n");
      write(root.path / "main.cpp", "int main(){return WRAPPER_VALUE;}\n");
      if (cOnlyChange)
      {
        write(root.path / "vix.toml", "format=2\n[project]\nname='mixed-wrapper-macros'\n"
            "[[targets]]\nname='helper'\nkind='static'\nlanguage='c'\nsources=['unit.c']\n"
            "[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\nuses={private=['helper']}\n");
        write(root.path / "unit.c", "int c_value(void){return WRAPPER_VALUE;}\n");
        write(root.path / "main.cpp", "extern \"C\" int c_value(void);\nint main(){return c_value();}\n");
      }
      NativeBuildRequest request; request.jobs = 2; request.projectRoot = root.path;
      request.compiler = cOnlyChange ? VIX_ENGINE_TEST_COMPILER : wrapper.string();
      request.cCompiler = wrapper.string(); request.target = "app"; request.profile = "release";
      const auto build = [&](int expected) {
        const auto result = Engine{}.build(request);
        if (!result.success()) std::fprintf(stderr, "%s\n", result.diagnostic.c_str());
        require(result.success(), "wrapper build did not publish its artifact");
        const auto app = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
            [](const auto &artifact) { return artifact.target == "app"; });
        require(app != result.plan.artifacts.end(), "wrapper executable artifact is missing");
        process::Command command; command.argv = {app->path.string()};
        const auto run = process::execute(command);
        require(run.started, "wrapper fixture executable could not start");
        if (run.exitCode != expected)
          std::fprintf(stderr, "%s: expected artifact exit %d, observed %d; scheduled tasks %llu\n",
                       cOnlyChange ? "C-only wrapper change" : "C++ wrapper change", expected, run.exitCode,
                       static_cast<unsigned long long>(result.execution.tasksRun));
        require(run.exitCode == expected, "observed compiler macro change reused an obsolete artifact");
        return result;
      };
      const auto first = build(41);
      require(build(41).execution.tasksRun == 0, "unchanged wrapper repeated build work");
      selected.set("42");
      const auto second = build(42);
      require(second.context.id != first.context.id, "observed wrapper settings shared a context identity");
      require(build(42).execution.tasksRun == 0, "changed wrapper context did not become current");
      selected.set("41");
      const auto restored = build(41);
      require(restored.context.id == first.context.id && restored.execution.tasksRun == 0,
              "restored wrapper settings did not reuse their verified context");
      selected.set("42");
      const auto again = build(42);
      require(again.context.id == second.context.id && again.execution.tasksRun == 0,
              "second return to wrapper settings repeated compilation or linkage");
      request.profile = "debug";
      const auto debug = build(42);
      require(debug.context.id != second.context.id && build(42).execution.tasksRun == 0,
              "wrapper profile contexts collided or repeated build work");
      request.profile = "release";
      const auto releaseAgain = build(42);
      require(releaseAgain.context.id == second.context.id && releaseAgain.execution.tasksRun == 0,
              "returning from Debug did not reuse the verified Release context");
    }
    std::puts("observed C/C++ predefines: wrapper A-B-A-B, transitive archives, artifacts and warm reuse passed");
  }
  catch (const std::exception &error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
