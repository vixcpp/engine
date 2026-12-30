#include "../src/MsvcNativeLinkCommand.hpp"
#include "../src/CompilerToolQueryDirectory.hpp"
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/NativeToolchain.hpp>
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
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
  std::string text(const fs::path &path) { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
  bool contains(const std::vector<std::string> &arguments, const std::string &value)
  { return std::find(arguments.begin(), arguments.end(), value) != arguments.end(); }
#if defined(VIX_TEST_LINK_COFF_COMPILER) && defined(VIX_TEST_LINK_COFF_TOOL)
  void execute(std::vector<std::string> arguments, const fs::path &root)
  {
    vix::engine::process::Command command;
    command.argv = std::move(arguments); command.workingDirectory = root; command.mergeStdErr = false;
    command.environment = {{"CL", ""}, {"_CL_", ""}, {"LINK", ""}, {"_LINK_", ""}, {"LIB", ""}};
    vix::engine::process::ObservationOptions options;
    options.standardInput = std::string_view{}; options.timeout = std::chrono::seconds{15}; options.retainedBytes = 1024 * 1024;
    options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
    const auto result = vix::engine::process::observe(command, options);
    if (!result.started || result.exitCode != 0) std::cerr << result.errorMessage << result.stdoutEvidence << result.stderrEvidence;
    require(result.started && result.exitCode == 0 && result.evidenceComplete && result.captureComplete && !result.interrupted && !result.timedOut,
        "COFF link fixture tool did not complete successfully");
  }
  void write(const fs::path &file, std::string_view value)
  {
    std::ofstream stream(file, std::ios::binary); stream.write(value.data(), static_cast<std::streamsize>(value.size())); stream.close();
    require(stream.good(), "cannot write isolated link fixture source");
  }
#endif
}
int main()
{
  try
  {
    d::CompilerToolQueryDirectory temporary;
    require(!temporary.path.empty(), "cannot claim isolated MSVC link fixture");
    const auto root = temporary.path / fs::path{u8"link paths \u00e9"}; fs::create_directory(root);
    d::MsvcNativeLinkCommandInput input;
    input.linker = root / "selected linker.exe"; input.output = root / "program.exe";
    input.platform = n::native_source_platform_from_compiler_target("x86_64-pc-windows-msvc");
    input.operands = {root / "one.obj", root / "library.lib", root / "one.obj"};
    input.programDatabase = root / "program.pdb"; input.linkMap = root / "program.map";
    input.options = {"/WX", "/OPT:NOREF", "/NODEFAULTLIB"};
    const auto command = d::make_msvc_native_link_command(input);
    require(command.valid() && command.arguments.front() == text(input.linker) && contains(command.arguments, "/MACHINE:X64") &&
        contains(command.arguments, "/PDBALTPATH:%_PDB%") && contains(command.arguments, "/OUT:" + text(input.output)) &&
        contains(command.arguments, "/MAP:" + text(*input.linkMap)), "typed LINK controls or Unicode output paths were lost");
    const auto begin = std::find(command.arguments.begin(), command.arguments.end(), text(input.operands.front()));
    require(begin != command.arguments.end() && std::equal(begin, begin + 3,
        std::vector<std::string>{text(input.operands[0]), text(input.operands[1]), text(input.operands[2])}.begin()),
        "LINK operands lost their order, duplication or individual argument boundaries");
    require(!contains(command.arguments, "-o") && !contains(command.arguments, "-shared"), "GNU output syntax reached MSVC LINK");
    auto invalid = input; invalid.programDatabase.reset();
    require(!d::make_msvc_native_link_command(invalid).valid(), "debug linkage lost its required PDB output");
    invalid = input; invalid.profile = "release";
    require(!d::make_msvc_native_link_command(invalid).valid(), "Release silently accepted an unrequested debug artifact");
    invalid.programDatabase.reset();
    require(d::make_msvc_native_link_command(invalid).valid(), "Release linkage without a PDB was rejected");
    for (const auto kind : {n::TargetKind::static_library, n::TargetKind::interface_library})
    { invalid = input; invalid.kind = kind; require(!d::make_msvc_native_link_command(invalid).valid(), "archive/interface was treated as an executable link"); }
    for (const auto option : {"/OUT:escaped.exe", "@response.rsp", "/LIBPATH:hidden", "/DEFAULTLIB:hidden", "/MACHINE:ARM64", "-Wl,--as-needed"})
    { invalid = input; invalid.options.push_back(option); require(!d::make_msvc_native_link_command(invalid).valid(), "raw option bypassed typed output/input or target controls"); }
    invalid = input; invalid.importLibrary = root / "bad.lib";
    require(!d::make_msvc_native_link_command(invalid).valid(), "executable silently produced an import library");
    invalid = input; invalid.programDatabase = input.output;
    require(!d::make_msvc_native_link_command(invalid).valid(), "primary and PDB output collided");
    invalid = input; invalid.operands.push_back(*input.programDatabase);
    require(!d::make_msvc_native_link_command(invalid).valid(), "link output overwrote an input");
    invalid = input; invalid.output = root / "sub" / ".." / "program.pdb";
    require(!d::make_msvc_native_link_command(invalid).valid(), "lexically equivalent output paths collided");
    invalid = input; invalid.operands = {"relative.obj"};
    require(!d::make_msvc_native_link_command(invalid).valid(), "relative implicit lookup operand was accepted");
    invalid = input; invalid.platform.operatingSystem = n::NativeOperatingSystem::linux_;
    require(!d::make_msvc_native_link_command(invalid).valid(), "MSVC LINK admitted an ELF platform");
    invalid = input; invalid.platform.architecture = n::NativeArchitecture::wasm32;
    require(!d::make_msvc_native_link_command(invalid).valid(), "MSVC LINK admitted a WebAssembly architecture");
    invalid = input; invalid.sanitizer = vix::engine::SanitizerMode::Thread;
    require(!d::make_msvc_native_link_command(invalid).valid(), "unsupported MSVC sanitizer was translated into a link command");
    invalid = input; invalid.output = root / fs::path{std::string{"bad\0.exe", 8}};
    require(!d::make_msvc_native_link_command(invalid).valid(), "NUL link output was accepted");
#if defined(VIX_TEST_LINK_COFF_COMPILER) && defined(VIX_TEST_LINK_COFF_TOOL)
    const auto source = root / "actual source.cpp", object = root / "actual object.obj";
    for (const auto triple : {"i686-pc-windows-msvc", "x86_64-pc-windows-msvc", "aarch64-pc-windows-msvc"})
      for (const bool shared : {false, true})
        for (const bool debug : {false, true})
        {
          write(source, shared ? "extern \"C\" __declspec(dllexport) int value(){return 41;}\nextern \"C\" int __stdcall _DllMainCRTStartup(void*,unsigned,void*){return 1;}\n" :
              "extern \"C\" void mainCRTStartup(){}\n");
          auto compile = std::vector<std::string>{VIX_TEST_LINK_COFF_COMPILER, "--driver-mode=cl", "--target=" + std::string{triple},
              "/nologo", "/c", "/Zl", "/GS-", "/Fo" + text(object), text(source)};
          if (debug) compile.push_back("/Z7");
          execute(compile, root);
          input.linker = fs::path{VIX_TEST_LINK_COFF_TOOL}; input.operands = {object};
          input.platform = n::native_source_platform_from_compiler_target(triple);
          input.kind = shared ? n::TargetKind::shared_library : n::TargetKind::executable;
          input.profile = debug ? "debug" : "release";
          input.output = root / (shared ? "actual library.dll" : "actual program.exe");
          input.programDatabase = debug ? std::optional{root / "actual symbols.pdb"} : std::nullopt;
          input.importLibrary = shared ? std::optional{root / "actual imports.lib"} : std::nullopt;
          input.options = {"/NODEFAULTLIB", "/SUBSYSTEM:CONSOLE"};
          const auto actual = d::make_msvc_native_link_command(input);
          require(actual.valid(), "real COFF link command was rejected"); execute(actual.arguments, root);
          const auto info = n::inspect_native_artifact(input.output);
          require(info.valid() && !info.archive && !info.machines.empty() && info.machines.front().format == n::NativeObjectFormat::pe &&
              n::native_artifact_target_issue(info, input.platform).empty(), "real linked image has an invalid PE format or target architecture");
          require(fs::file_size(*input.linkMap) > 0, "requested LINK map was not actually produced");
          if (debug) require(fs::file_size(*input.programDatabase) > 0, "debug LINK did not actually produce its PDB");
          if (shared)
          {
            const auto library = n::inspect_native_artifact(*input.importLibrary);
            if (!library.valid() || !library.archive || !n::native_artifact_target_issue(library, input.platform).empty())
              std::cerr << triple << ": " << library.issue << ' ' << n::native_artifact_target_issue(library, input.platform) << '\n';
            require(library.valid() && library.archive && n::native_artifact_target_issue(library, input.platform).empty() &&
                library.coffImportLibraries == std::vector<std::string>{text(input.output.filename())} &&
                !n::native_artifact_target_issue(library, input.platform, true).empty(),
                "shared LINK did not produce a compatible import library");
          }
          fs::remove(input.output); fs::remove(object); fs::remove(*input.linkMap);
          if (input.programDatabase) fs::remove(*input.programDatabase);
          if (input.importLibrary) fs::remove(*input.importLibrary);
        }
#endif
    std::cout << checks << " MSVC link command checks passed; Windows execution NOT RUN\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
