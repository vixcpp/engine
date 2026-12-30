#include "../src/MsvcArgumentFile.hpp"
#include "../src/WindowsArguments.hpp"
#include "Utf8TestMain.hpp"
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
  std::string text(const fs::path &path) { const auto value = path.u8string(); return {value.begin(), value.end()}; }
  fs::path argument_file(const process::Command &command)
  {
    require(command.argv.size() == 2 && command.argv[1].starts_with('@'), "long command was not transported through one owned response file");
    const auto name = command.argv[1].substr(1); return fs::path{std::u8string{name.begin(), name.end()}};
  }
  void write(const fs::path &file, std::string_view bytes)
  { std::ofstream output(file, std::ios::binary); output << bytes; output.close(); require(output.good(), "cannot write argument fixture"); }
#ifdef VIX_ENGINE_TEST_CLANG
  void real_tools(const fs::path &root)
  {
    const auto compiler = root / "clang-cl";
    fs::create_symlink(VIX_ENGINE_TEST_CLANG, compiler);
    const auto source = root / fs::path{u8"source space \u00e9.c"}, object = root / fs::path{u8"object space \u00e9.obj"};
    write(source, "int mainCRTStartup(void){return 41;}\n");
    BuildTask compile; compile.id = "compile"; compile.kind = BuildTaskKind::Compile; compile.msvcArgumentFile = true;
    compile.command = {text(compiler), "--target=x86_64-pc-windows-msvc", "/nologo", "/c", "/Zl", "/Fo" + text(object), "/Tc" + text(source)};
    for (unsigned index = 0; index < 3000; ++index) compile.command.push_back("/DVIX_ARGUMENT_" + std::to_string(index) + "=1");
    BuildTask link; link.id = "link"; link.kind = BuildTaskKind::Link; link.msvcArgumentFile = true; link.deps = {"compile"};
    const auto executable = root / "program.exe";
    link.command = {VIX_ENGINE_TEST_LLD_LINK, "/NOLOGO", "/NODEFAULTLIB", "/ENTRY:mainCRTStartup", "/SUBSYSTEM:CONSOLE", "/OUT:" + text(executable), text(object)};
    for (unsigned index = 0; index < 2400; ++index) link.command.push_back("/INCREMENTAL:NO");
    BuildTask archive; archive.id = "archive"; archive.kind = BuildTaskKind::Archive; archive.msvcArgumentFile = true; archive.deps = {"compile"};
    const auto library = root / "library.lib";
    archive.command = {VIX_ENGINE_TEST_LLVM_LIB, "/NOLOGO", "/OUT:" + text(library)};
    for (unsigned index = 0; index < 600; ++index) archive.command.push_back(text(object));
    Options options; options.projectDir = root; options.jobs = 1; options.tasks = {compile, link, archive};
    for (auto &task : options.tasks) { task.workingDirectory = root; task.timeout = std::chrono::seconds{20}; }
    const auto built = Engine{}.execute(options);
    if (!built.success()) for (const auto &task : built.taskResults) std::cerr << task.taskId << ": " << task.output << '\n';
    require(built.success() && built.tasksRun == 3, "real Clang CL/LINK/LIB response transport failed");
    for (const auto &file : {object, executable, library})
    {
      const auto info = native::inspect_native_artifact(file);
      require(info.valid() && native::native_artifact_target_issue(info,
          {native::NativeOperatingSystem::windows, native::NativeArchitecture::x86_64}).empty(),
          "response transport produced an incompatible COFF/PE artifact");
    }
    options.taskExecutor = [](BuildTask &) { return BuildTaskResult{}; };
    for (auto &task : options.tasks) task.timeout = std::chrono::milliseconds{};
    const auto unowned = Engine{}.execute(options);
    require(!unowned.success() && !unowned.diagnostics.empty() && unowned.diagnostics.front().title.find("MSVC argument-file transport requires an Engine-owned") != std::string::npos,
        "custom executor certified Engine-owned argument-file lifetime");
  }
#endif
}
int engine_test_main(int argc, char **argv)
{
  try
  {
    if (argc == 2 && std::string_view{argv[1]}.starts_with('@'))
    {
      const auto file = engine_test_argument_path(std::string_view{argv[1]}.substr(1));
      std::ifstream input(file, std::ios::binary); std::string prefix(21, '\0'); input.read(prefix.data(), 21); input.close();
      require(prefix.starts_with("\xef\xbb\xbf\"--owned-tamper\"\n"), "unexpected argument mutation child invocation");
      write(file, "changed during owned execution"); return 0;
    }
    native::detail::CompilerToolQueryDirectory root; require(!root.path.empty(), "cannot claim isolated argument fixture");
    process::Command shortCommand; shortCommand.argv = {"tool", "a b", "literal\\\"quote"};
    const auto direct = shortCommand.argv;
    detail::MsvcArgumentFile small(shortCommand, true);
    require(small.issue().empty() && small.validate() && shortCommand.argv == direct, "short MSVC command acquired unnecessary file transport");
    process::Command logical; logical.argv = {"tool", "", "literal\\\"quote", "trailing slash \\"};
    for (unsigned index = 0; index < 1500; ++index) logical.argv.push_back("/Ipath with spaces and \xc3\xa9/" + std::to_string(index));
    const auto original = logical.argv;
    fs::path owned;
    {
      detail::MsvcArgumentFile response(logical, true);
      require(response.issue().empty() && response.validate(), "cannot prepare bounded Unicode response contents");
      owned = argument_file(logical);
      std::ifstream input(owned, std::ios::binary); std::string bytes{std::istreambuf_iterator<char>{input}, {}};
      require(bytes.starts_with("\xef\xbb\xbf"), "response file lacks its explicit UTF-8 BOM");
      std::size_t offset = 3, index = 1;
      while (offset < bytes.size())
      {
        const auto end = bytes.find('\n', offset); require(end != bytes.npos, "response argument line is incomplete");
        const auto decoded = detail::parse_windows_arguments(std::string_view{bytes}.substr(offset, end - offset), 32767, 1);
        require(decoded && decoded->size() == 1 && index < original.size() && decoded->front() == original[index++],
            "response transport changed an argument, its order, quotes or encoding");
        offset = end + 1;
      }
      require(index == original.size(), "response transport dropped logical arguments");
      auto another = process::Command{}; another.argv = original;
      detail::MsvcArgumentFile concurrent(another, true);
      require(concurrent.issue().empty() && argument_file(another) != owned, "concurrent argument operations shared mutable files");
      write(owned, "modified"); require(!response.validate() && response.issue().find("changed") != std::string::npos,
          "mutated response input certified a successful process");
    }
    require(!fs::exists(owned.parent_path()), "owned argument storage survived operation cleanup");
    process::Command opaque; opaque.argv = {"tool", "@external.rsp"};
    detail::MsvcArgumentFile unsafe(opaque, true);
    require(!unsafe.issue().empty(), "external response inputs bypassed native admission");
    process::Command malformed; malformed.argv = original; malformed.argv[1] = "line\nbreak";
    detail::MsvcArgumentFile invalid(malformed, true);
    require(invalid.issue().find("controls") != std::string::npos, "newline injected a response argument");
    BuildTask tamper; tamper.id = "tamper"; tamper.kind = BuildTaskKind::Compile; tamper.msvcArgumentFile = true;
    tamper.command = original; tamper.command[0] = text(fs::absolute(engine_test_argument_path(argv[0])));
    tamper.command[1] = "--owned-tamper"; tamper.timeout = std::chrono::seconds{10};
    Options mutation; mutation.jobs = 1; mutation.tasks = {tamper};
    const auto changed = Engine{}.execute(mutation);
    require(!changed.success() && changed.taskResults.size() == 1 && changed.taskResults.front().started &&
        changed.taskResults.front().exitCode == 0 && changed.taskResults.front().errorMessage.find("response contents changed") != std::string::npos,
        "a successful process certified response contents modified during execution");
    require(mutation.tasks.front().command == tamper.command, "physical response path replaced the logical task identity");
#ifdef VIX_ENGINE_TEST_CLANG
    real_tools(root.path);
#endif
    std::cout << checks << " owned MSVC argument transport checks passed; real Windows/MSVC execution NOT RUN\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
