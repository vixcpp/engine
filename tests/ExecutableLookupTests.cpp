#include <vix/engine/ExecutableLookup.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>
#include "EnvGuard.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto next = fs::temp_directory_path() / ("vix executable lookup " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(next)) { path = next; return; }
      }
      throw std::runtime_error("cannot create isolated executable lookup fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void run(const fs::path &path, std::string_view mode, int expected)
  {
    vix::engine::process::Command command; command.argv = {path.string(), std::string{mode}};
    const auto result = vix::engine::process::execute(command);
    require(result.started && result.exitCode == expected, "resolver selected the wrong executable behavior or argv[0]");
  }
}
int main(int argc, char **argv)
{
  if (argc == 2 && std::string_view{argv[1]} == "--marker")
    return fs::canonical(argv[0]).parent_path().filename() == "physical" ? 41 : 42;
  if (argc == 2 && std::string_view{argv[1]} == "--name")
    return fs::path{argv[0]}.filename() == "selected-alias" ? 43 : 44;
  Root root;
  const auto lexical = root.path / "lexical";
  const auto physical = root.path / "physical";
  fs::create_directories(lexical); fs::create_directories(physical / "child");
  fs::copy_file(fs::absolute(argv[0]), lexical / "selected");
  fs::copy_file(fs::absolute(argv[0]), physical / "selected");
  fs::create_directory_symlink(physical / "child", lexical / "jump");
  const auto requested = lexical / "jump" / ".." / "selected";
  const auto selected = vix::engine::resolve_executable_on_path(requested);
  require(selected && fs::equivalent(*selected, physical / "selected"),
      "lexical normalization changed the selected executable across a directory symlink");
  run(*selected, "--marker", 41);
  run(lexical / "selected", "--marker", 42);
  const auto relative = vix::engine::resolve_executable_on_path(fs::path{"jump"} / ".." / "selected", lexical);
  require(relative && fs::equivalent(*relative, physical / "selected"), "relative executable resolution changed its filesystem meaning");
  run(*relative, "--marker", 41);
  require(vix::engine::resolve_executable_on_path(physical / "." / "selected") == physical / "selected",
      "safe normalization no longer preserves equivalent executable paths");
  fs::create_symlink(physical / "selected", lexical / "selected-alias");
  const auto alias = vix::engine::resolve_executable_on_path(lexical / "selected-alias");
  require(alias && alias->filename() == "selected-alias", "resolution erased a meaningful executable basename");
  run(*alias, "--name", 43);
  namespace n = vix::engine::native;
  struct WorkingDirectory
  {
    fs::path previous{fs::current_path()};
    ~WorkingDirectory() { std::error_code error; fs::current_path(previous, error); }
  } restoreDirectory;
  fs::current_path(lexical);
  vix::engine::tests::EnvGuard cc("CC"), path("PATH");
  cc.set("../physical/selected");
  const auto inherited = n::resolve_native_environment_tool("CC", "unused", physical / "child", nullptr);
  require(inherited && fs::equivalent(*inherited, physical / "selected"),
      "inherited relative compiler was rebased to the project directory");
  n::NativeToolchainEnvironment closed{{{"CC", "../selected"}, {"PATH", ""}}};
  const auto explicitTool = n::resolve_native_environment_tool("CC", "unused", physical / "child", &closed);
  require(explicitTool && fs::equivalent(*explicitTool, physical / "selected"),
      "closed environment relative compiler lost its project-owned directory");
  cc.set("selected"); path.set("../physical");
  const auto inheritedPath = n::resolve_native_environment_tool("CC", "unused", physical / "child", nullptr);
  require(inheritedPath && fs::equivalent(*inheritedPath, physical / "selected"),
      "inherited relative PATH entry was rebased to the project directory");
  fs::permissions(physical / "selected", fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace);
  require(!vix::engine::resolve_executable_on_path(requested), "a non-executable candidate was selected");
}
