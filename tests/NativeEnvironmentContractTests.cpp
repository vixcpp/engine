#include <vix/engine/NativeToolchainEnvironment.hpp>
#include <vix/engine/BuildTask.hpp>
#include <algorithm>
#include <cstdio>
#include <stdexcept>

using namespace vix::engine;
using namespace vix::engine::native;
namespace
{
  void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
}
int main()
{
  try
  {
    NativeToolchainEnvironment environment{{{"PATH", "tools"}, {"ProgramFiles(x86)", "SDK"},
        {"VIX_ENV_\xce\xbb", "first"}}};
    require(environment.issue().empty() && !environment.identity().empty(), "valid native environment rejected");
    require(environment.value("ProgramFiles(x86)") == "SDK", "native SDK name was not accessible");
    auto reordered = environment;
    std::reverse(reordered.variables.begin(), reordered.variables.end());
    require(reordered.identity() == environment.identity(), "environment order changed its identity");
    process::Command command;
#ifdef _WIN32
    require(environment.value("vix_env_\xce\x9b") == "first", "Windows Unicode key lookup was case-sensitive");
    command.environment = {{"vix_env_\xce\x9b", "override"}};
#else
    require(!environment.value("vix_env_\xce\x9b"), "POSIX native environment became case-insensitive");
    command.environment = {{"VIX_ENV_\xce\xbb", "override"}};
#endif
    environment.apply(command);
    require(!command.inheritEnvironment && command.environment.size() == environment.variables.size(),
            "environment override duplicated an equivalent variable or inherited parent data");
    require(NativeToolchainEnvironment{command.environment}.value("VIX_ENV_\xce\xbb") == "override",
            "command override was lost");
    BuildTask task;
    task.environment = command.environment;
    environment.apply(task);
    require(!task.inheritEnvironment && task.environment == command.environment, "task and process environments disagree");
    auto duplicate = environment;
#ifdef _WIN32
    duplicate.variables.emplace_back("vix_env_\xce\x9b", "duplicate");
#else
    duplicate.variables.emplace_back("VIX_ENV_\xce\xbb", "duplicate");
#endif
    require(duplicate.issue().find("duplicate") != std::string::npos && duplicate.identity().empty(),
            "duplicate variable certified a native environment identity");
    for (const auto &entry : std::vector<std::pair<std::string, std::string>>{
        {"", "value"}, {"A=B", "value"}, {std::string{"A\0B", 3}, "value"}, {"KEY", std::string{"a\0b", 3}}})
      require(!NativeToolchainEnvironment{{entry}}.issue().empty(), "invalid native environment accepted");
#ifdef _WIN32
    for (const auto &entry : std::vector<std::pair<std::string, std::string>>{{"bad_\xff", "value"}, {"KEY", "bad_\xff"}})
      require(NativeToolchainEnvironment{{entry}}.issue().find("UTF-8") != std::string::npos,
              "invalid Windows environment encoding was not rejected");
#endif
    std::puts("native environment identity, SDK names, overrides and validation passed");
  }
  catch (const std::exception &error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
