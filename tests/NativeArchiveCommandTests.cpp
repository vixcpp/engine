#include "../src/NativeArchiveCommand.hpp"
#include <vix/engine/NativeArchiver.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/Process.hpp>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace d = n::detail;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message)
  { ++checks; if (!value) throw std::runtime_error(message); }
  std::string text(const fs::path &path) { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
  void write(const fs::path &file, std::string_view value)
  {
    std::ofstream out(file, std::ios::binary); out.write(value.data(), static_cast<std::streamsize>(value.size())); out.close();
    require(out.good(), "cannot write archive command fixture");
  }
#if defined(VIX_TEST_ARCHIVE_COFF_COMPILER) && defined(VIX_TEST_ARCHIVE_COFF_TOOL)
  void execute(std::vector<std::string> arguments, const fs::path &root)
  {
    vix::engine::process::Command command;
    command.argv = std::move(arguments); command.workingDirectory = root; command.mergeStdErr = false;
    command.environment = {{"CL", ""}, {"_CL_", ""}};
    vix::engine::process::ObservationOptions options;
    options.standardInput = std::string_view{}; options.timeout = std::chrono::seconds{15}; options.retainedBytes = 1024 * 1024;
    options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
    const auto result = vix::engine::process::observe(command, options);
    if (!result.started || result.exitCode != 0) std::cerr << result.errorMessage << result.stdoutEvidence << result.stderrEvidence;
    require(result.started && result.exitCode == 0 && result.evidenceComplete && result.captureComplete && !result.interrupted && !result.timedOut,
        "archive fixture tool did not complete successfully");
  }
#endif
}
int main()
{
  try
  {
    d::CompilerToolQueryDirectory temporary;
    require(!temporary.path.empty(), "cannot claim isolated archive command fixture");
    const auto root = temporary.path, tools = root / "selected tools", pathTools = root / "path tools";
    fs::create_directory(tools); fs::create_directory(pathTools);
    const auto executable = tools / "selected.exe", output = root / fs::path{u8"library \u03bb.lib"};
    const std::vector<fs::path> objects{root / "first object.obj", root / fs::path{u8"second \u03bb.obj"}, root / "first object.obj"};
    for (const auto family : {"gcc", "clang", "apple-clang", "msvc"})
    {
      const auto command = d::make_native_archive_command(executable, output, objects, family);
      require(command.valid() && command.arguments.size() == 6 && command.arguments.front() == text(executable), "archive dialect was rejected or lost its actual tool");
      require(command.arguments[1] == (std::string_view{family} == "msvc" ? "/NOLOGO" : "rcs") &&
          command.arguments[2] == (std::string_view{family} == "msvc" ? "/OUT:" + text(output) : text(output)), "archive command received another toolchain's output syntax");
      require(std::equal(command.arguments.begin() + 3, command.arguments.end(),
          std::vector<std::string>{text(objects[0]), text(objects[1]), text(objects[2])}.begin()), "archive object ordering, duplicates or individual arguments changed");
      const auto staged = d::make_native_archive_command(executable, root / "staged library.lib", objects, family);
      require(staged.valid() && command.arguments[2] != staged.arguments[2] &&
          std::equal(command.arguments.begin() + 3, command.arguments.end(), staged.arguments.begin() + 3), "staged archive output changed its object inputs");
    }
    auto lto = d::make_native_archive_command(executable, output, objects, "msvc", true);
    require(lto.valid() && lto.arguments[3] == "/LTCG", "MSVC interprocedural archive policy was omitted");
    require(!d::make_native_archive_command(executable, output, objects, "unknown").valid() &&
        !d::make_native_archive_command("relative-tool", output, objects, "msvc").valid() &&
        !d::make_native_archive_command(executable, "relative-output", objects, "gcc").valid() &&
        !d::make_native_archive_command(executable, output, {output}, "msvc").valid() &&
        !d::make_native_archive_command(executable, output, {"relative.obj"}, "gcc").valid() &&
        !d::make_native_archive_command(executable, output, {}, "msvc").valid(), "invalid archive request was admitted");
    const auto nul = root / fs::path{std::string{"bad\0name", 8}};
    require(!d::make_native_archive_command(executable, output, {nul}, "gcc").valid(), "NUL archive argument was admitted");
    n::NativeToolchainEnvironment environment;
    environment.variables = {{"PATH", text(pathTools)}, {"PATHEXT", ".EXE"}};
    const auto tool = [&](const fs::path &file) { write(file, "controlled resolver fixture"); fs::permissions(file, fs::perms::owner_exec, fs::perm_options::add); };
    const auto selected = [&] { return n::resolve_native_archiver(text(executable), "x86_64-pc-windows-msvc", root, &environment, "msvc"); };
    require(!selected(), "MSVC archive resolver silently selected a host GNU archiver");
    tool(pathTools / "lib.exe");
    require(selected() == pathTools / "lib.exe", "configured developer PATH librarian was not selected");
    tool(tools / "llvm-lib.exe");
    require(selected() == tools / "llvm-lib.exe", "compiler-owned LLVM librarian was ignored");
    tool(tools / "lib.exe");
    require(selected() == tools / "lib.exe", "conventional compiler-owned MSVC librarian was ignored");
    environment.variables.emplace_back("AR", text(pathTools / "lib.exe"));
    require(selected() == pathTools / "lib.exe", "explicit archive tool override was ignored");
    environment.variables.back().second = text(root / "missing.exe");
    require(!selected(), "missing explicit archive override silently fell back to another tool");
    environment.variables.pop_back(); tool(pathTools / "ar");
    const auto apple = n::resolve_native_archiver(text(executable), "aarch64-apple-darwin", root, &environment, "apple-clang");
    if (n::native_host_source_platform().operatingSystem == n::NativeOperatingSystem::macos)
      require(apple == pathTools / "ar", "native Apple archiver fallback was ignored");
    else require(!apple, "foreign Apple archive selected the host's ordinary ar");
#if defined(VIX_TEST_ARCHIVE_COFF_COMPILER) && defined(VIX_TEST_ARCHIVE_COFF_TOOL)
    const auto source = root / "source file.cpp", object = root / "actual object.obj";
    write(source, "extern \"C\" int value(){return 41;}\n");
    for (const auto triple : {"i686-pc-windows-msvc", "x86_64-pc-windows-msvc", "aarch64-pc-windows-msvc"})
    {
      execute({VIX_TEST_ARCHIVE_COFF_COMPILER, "--driver-mode=cl", "--target=" + std::string{triple}, "/nologo", "/c", "/Fo" + text(object), text(source)}, root);
      const auto command = d::make_native_archive_command(fs::path{VIX_TEST_ARCHIVE_COFF_TOOL}, output, {object}, "msvc");
      require(command.valid(), "actual LLVM librarian command was rejected"); execute(command.arguments, root);
      const auto info = n::inspect_native_artifact(output);
      require(info.valid() && info.archive && n::native_artifact_target_issue(info, n::native_source_platform_from_compiler_target(triple), true).empty(),
          "actual MSVC-dialect archive has an invalid machine or format");
      fs::remove(output); fs::remove(object);
    }
#endif
    std::cout << checks << " native archive command checks passed; Windows execution NOT RUN\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
