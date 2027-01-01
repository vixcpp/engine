#include <vix/engine/NativeCompileDatabase.hpp>
#include <vix/engine/CompileCommands.hpp>
#include <iostream>
#include <stdexcept>

namespace n = vix::engine::native;
namespace e = vix::engine;

static void require(bool value, const char *message)
{ if (!value) throw std::runtime_error(message); }

int main()
try
{
  n::NativeBuildPlan plan;
  require(!n::native_compilation_database(plan).json, "missing metadata cannot certify a compilation database");
  const auto directory = std::filesystem::current_path() / std::filesystem::path{std::u8string{u8"source directory Ω"}};
  plan.compileCommands.push_back({directory, directory / "source file.cpp", directory / "object file.o",
      {"compiler with spaces", "-DVALUE=literal $HOME;quoted\"text", "-c", "source file.cpp", "-o", "object file.o"}, {}});
  const auto database = n::native_compilation_database(plan);
  require(database.json.has_value(), "native logical compilation must serialize");
  const auto entries = e::parse_compile_commands_text(*database.json);
  require(entries && entries->size() == 1, "existing compilation database parser must consume native metadata");
  require(entries->front().arguments == plan.compileCommands.front().arguments,
      "logical argv bytes and order cannot change during tooling projection");
  require(entries->front().directory == directory && entries->front().source == directory / "source file.cpp" &&
      entries->front().output == directory / "object file.o", "source and output identities must be retained");
  plan.issues.push_back("invalid plan");
  require(!n::native_compilation_database(plan).json, "invalid plans must not supply tooling metadata");
  plan.issues.clear();
  plan.compileCommands.front().rawCommand = "do not interpret this as a shell";
  require(!n::native_compilation_database(plan).json, "native metadata must preserve argv without a shell interpretation");
  plan.compileCommands.front().rawCommand.clear();
  plan.compileCommands.front().arguments.front() = std::string(1, static_cast<char>(0xff));
  require(!n::native_compilation_database(plan).json, "unrepresentable text must produce an explicit error");
  plan.compileCommands.front().arguments.front() = std::string(17u * 1024u * 1024u, 'x');
  require(!n::native_compilation_database(plan).json, "oversized tooling metadata must be bounded before encoding");
  std::cout << "Native compilation database logical argv and bounded projection PASS\n";
  return 0;
}
catch (const std::exception &error)
{ std::cerr << error.what() << '\n'; return 1; }
