#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/NativeLinkOptions.hpp>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

using namespace vix::engine;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
}
int main(int argc, char **argv)
{
  if (argc == 2 && std::string{argv[1]} == "untracked-input")
  {
    NativeBuildRequest request; request.jobs = 2;
    request.projectRoot = "not-an-accessible-native-project";
    request.compiler = "compiler-that-must-not-run";
    const auto result = Engine{}.build(request);
    require(result.execution.status == ExecutionStatus::Unsupported && result.execution.exitCode == 2 &&
        result.diagnostic.find("LDFLAGS: unsupported or untracked") != std::string::npos,
        "untracked link input was not rejected before project/tool access");
    require(result.plan.tasks.empty() && result.execution.taskResults.empty(), "invalid link options started work");
    return 0;
  }
  require(!validate_gnu_native_link_options({"-Wl,-fixup_chains"}) &&
      !validate_gnu_native_link_options({"-Xlinker", "-no_fixup_chains"}), "Darwin fixup tuning was confused with an untracked file input");
  require(!validate_gnu_native_link_options({"-Wl,-search_dylibs_first,-search_paths_first"}) &&
      !validate_gnu_native_link_options({"-Xlinker", "-search_dylibs_first"}), "Darwin search ordering was rejected as an opaque file input");
  for (const auto *flags : {"/external/library.a", "@response", "-Wl,--version-script=exports.map", "-Lvendor -lcomponent",
      "-Wl,-fixup_chains,/external/library.a", "-Wl,-no_fixup_chains,@response",
      "-Wl,-search_dylibs_first,/external/library.a", "-Wl,-search_paths_first,@response"})
  {
    process::Command command;
    command.argv = {std::filesystem::absolute(argv[0]).string(), "untracked-input"};
    command.environment.emplace_back("LDFLAGS", flags);
    const auto result = process::execute(command);
    if (!result.success()) std::cerr << result.output;
    require(result.success(), "Engine native entry accepted untracked link inputs");
  }
}
