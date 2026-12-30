#include "../src/MsvcNativeEnvironment.hpp"
#include "../src/CompilerToolQueryDirectory.hpp"
#include "../src/NativePlatformEnvironment.hpp"
#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace d = n::detail;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
  std::string text(const fs::path &path) { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
}
int main()
{
  try
  {
    d::CompilerToolQueryDirectory temporary;
    require(!temporary.path.empty(), "cannot claim isolated MSVC environment fixture");
    const auto owner = temporary.path / fs::path{u8"project \u03bb"};
    fs::create_directory(owner);
    n::NativeToolchainEnvironment environment;
    const auto toolVariables = d::native_platform_tool_environment("x86_64-pc-windows-msvc");
    require(std::find(toolVariables.begin(), toolVariables.end(), "_LINK_") != toolVariables.end() &&
        d::native_platform_tool_environment("x86_64-linux-gnu").empty(),
        "appended LINK environment options were omitted from Windows toolchain/cache identity or leaked into GNU contexts");
    auto resolved = d::resolve_msvc_link_environment(owner, &environment);
    require(resolved.valid() && resolved.libraryDirectories == std::vector<fs::path>{owner} &&
        resolved.prependArguments.empty() && resolved.appendArguments.empty(), "closed environment invented SDK/runtime roots or omitted LINK cwd lookup");
    environment.variables = {{"LIB", "\"SDK libraries\";;other;./SDK libraries/;" + text(owner / "absolute libraries")},
        {"LINK", "/opt:ref /WX:NO"}, {"_LINK_", "/OPT:NOREF /WX"}, {"LIBPATH", "metadata only"}};
    const auto original = environment.variables;
    resolved = d::resolve_msvc_link_environment(owner, &environment);
    require(resolved.valid() && resolved.libraryDirectories == std::vector<fs::path>{owner, owner / "SDK libraries", owner / "other", owner / "absolute libraries"},
        "MSVC LIB lookup changed directory order, empty entry semantics, Unicode or owner-relative paths");
    require(resolved.prependArguments == std::vector<std::string>{"/opt:ref", "/WX:NO"} &&
        resolved.appendArguments == std::vector<std::string>{"/OPT:NOREF", "/WX"} && environment.variables == original,
        "LINK/_LINK_ argument order or original environment execution authority was changed");
    require(std::find(resolved.libraryDirectories.begin(), resolved.libraryDirectories.end(), owner / "metadata only") == resolved.libraryDirectories.end(),
        "LIBPATH metadata references were confused with native LIB search roots");
    environment.variables = {{"LIB", "alias/../runtime"}};
    resolved = d::resolve_msvc_link_environment(owner, &environment);
    require(resolved.valid() && resolved.libraryDirectories.back() == owner / "alias/../runtime",
        "lexical normalization changed possible symlink/parent lookup semantics");
    for (const auto *name : {"LINK", "_LINK_"})
      for (const auto *value : {"/OUT:escape.exe", "/LIBPATH:hidden", "/DEFAULTLIB:hidden", "@hidden.rsp", "untracked.lib", "/DEBUG:FULL", "\"/WX"})
      {
        environment.variables = {{name, value}};
        const auto invalid = d::resolve_msvc_link_environment(owner, &environment);
        require(!invalid.valid() && invalid.issue.starts_with(std::string{name} + ':'), "untracked inherited LINK input/output did not identify its originating variable");
        n::NativeToolchainIdentity reported;
        reported.compilerFamily = "msvc"; reported.compilerTarget = "x86_64-pc-windows-msvc";
        n::NativeProject project;
        n::NativeTarget target; target.name = "app"; target.kind = n::TargetKind::executable; target.sources = {"not accessed.cpp"};
        project.targets.push_back(target);
        const auto build = owner / "must not prepare";
        const auto plan = n::plan_native_project(project, owner, build, "compiler-that-must-not-run", "controlled-metadata", "release",
            vix::engine::SanitizerMode::None, std::nullopt, {}, {}, std::nullopt, nullptr, nullptr, nullptr,
            nullptr, &environment, n::NativeBuildRole::target, nullptr, {}, nullptr, &reported);
        require(!plan.valid() && plan.issues.front() == invalid.issue && plan.tasks.empty() && !fs::exists(build),
            "public native planning failed to reject inherited link controls before source/tool access or output preparation");
        project.targets.front().kind = n::TargetKind::static_library;
        const auto archive = n::plan_native_project(project, owner, build, "compiler-that-must-not-run", "controlled-metadata", "release",
            vix::engine::SanitizerMode::None, std::nullopt, {}, {}, std::nullopt, nullptr, nullptr, nullptr,
            nullptr, &environment, n::NativeBuildRole::target, nullptr, {}, nullptr, &reported);
        require(!archive.valid() && archive.issues.front() != invalid.issue && !fs::exists(build),
            "LINK-only environment admission incorrectly applied to a librarian operation");
      }
    for (const auto &value : {std::string{"bad\"root"}, std::string(65537, 'x'), std::string{"bad\0root", 8}})
    {
      environment.variables = {{"LIB", value}};
      require(!d::resolve_msvc_link_environment(owner, &environment).valid(), "malformed or excessive LIB environment was accepted");
    }
    environment.variables = {{"LINK", std::string(32768, ' ')} };
    require(!d::resolve_msvc_link_environment(owner, &environment).valid(), "LINK environment exceeded its native argument limit");
    std::string many;
    for (unsigned index = 0; index < 62; ++index) { if (index) many += ';'; many += "root" + std::to_string(index); }
    environment.variables = {{"LIB", many}};
    require(d::resolve_msvc_link_environment(owner, &environment).valid(), "bounded LIB roots were rejected");
    environment.variables.front().second += ";root62";
    require(!d::resolve_msvc_link_environment(owner, &environment).valid(), "LIB namespace root limit was not enforced including linker cwd");
    require(!d::resolve_msvc_link_environment("relative-owner", &environment).valid(), "link environment silently used ambient cwd");
#ifdef _WIN32
    environment.variables = {{"LIB", "D:drive-relative"}};
    require(!d::resolve_msvc_link_environment(owner, &environment).valid(), "drive-relative SDK root was accepted");
#endif
    std::cout << checks << " MSVC link environment checks passed; no Windows SDK or linker was executed\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
