#include <vix/engine/NativeBuildControls.hpp>
#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <chrono>
#include <vix/engine/NativeLinkOptions.hpp>
#include <iostream>
#include <stdexcept>

namespace n = vix::engine::native;
using vix::engine::SanitizerMode;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message)
  { ++checks; if (!value) throw std::runtime_error(message); }
}
int main()
{
  try
  {
    const n::NativeSourcePlatform windows{n::NativeOperatingSystem::windows, n::NativeArchitecture::x86_64};
    require(n::native_final_artifact_toolchain_issue(windows, "msvc").empty(), "MSVC final-stage dialect was rejected");
    require(n::native_final_artifact_toolchain_issue(windows, "clang").find("intermediate-only") != std::string::npos,
        "GNU Windows final-stage limit was misclassified as a different platform SDK failure");
    using vix::engine::validate_msvc_native_link_options;
    for (const auto *value : {"/NOLOGO", "/OPT:REF", "-opt:noref,icf=2", "/OPT:NOICF,LBR,NOLBR", "/INCREMENTAL:NO",
        "/WX", "/wx:no", "/WX:4000,4999", "/DYNAMICBASE", "/DYNAMICBASE:NO", "/NXCOMPAT", "/NXCOMPAT:NO",
        "/HIGHENTROPYVA", "/FIXED:NO", "/LARGEADDRESSAWARE", "/NODEFAULTLIB", "/NODEFAULTLIB:example.lib",
        "/SUBSYSTEM:CONSOLE", "/SUBSYSTEM:windows,6.01", "/SUBSYSTEM:CONSOLE,65535.65535"})
      require(!validate_msvc_native_link_options({value}), "MSVC scalar link tuning was rejected");
    for (const auto *value : {"", "@response.rsp", "/LIBPATH:untracked", "/DEFAULTLIB:untracked.lib", "untracked.lib",
        "/WHOLEARCHIVE:untracked.lib", "/DEF:exports.def", "/OUT:escaped.exe", "/PDB:escaped.pdb", "/IMPLIB:escaped.lib",
        "/MAP:escaped.map", "/ILK:escaped.ilk", "/LINKREPRO:escaped", "/MACHINE:ARM64", "/DLL", "/NOIMPLIB", "/NOEXP",
        "/LTCG", "/DEBUG:FULL", "/INCREMENTAL", "/INCREMENTAL:YES", "/MANIFESTINPUT:external.xml", "/FORCE:UNRESOLVED",
        "/OPT:", "/OPT:REF,", "/OPT:,ICF", "/OPT:ICF=@response", "/OPT:ICF=-1", "/OPT:ICF=4294967296", "/OPT:REF,unknown",
        "/WX:", "/WX:3999", "/WX:5000", "/WX:4000,", "/WX:40000", "/WX:4000,@response", "/NODEFAULTLIB:",
        "/NODEFAULTLIB:directory/file.lib", "/SUBSYSTEM:", "/SUBSYSTEM:EFI_APPLICATION", "/SUBSYSTEM:CONSOLE,",
        "/SUBSYSTEM:CONSOLE,6.", "/SUBSYSTEM:CONSOLE,6.1.2", "/SUBSYSTEM:CONSOLE,65536", "/SUBSYSTEM:CONSOLE,6,@response",
        "/NOLOGO\n", "-Wl,--as-needed"})
    {
      const auto issue = validate_msvc_native_link_options({"/NOLOGO", value});
      require(issue && issue->argument == 1 && issue->message.find("MSVC") != std::string::npos,
          "untracked MSVC link input/output or malformed option was accepted without its argument location");
    }
    require(validate_msvc_native_link_options({std::string{"/WX\0evil", 8}}).has_value(), "NUL MSVC option was accepted");
    require(validate_msvc_native_link_options({std::string(1024 * 1024 + 1, 'x')}).has_value() &&
        validate_msvc_native_link_options(std::vector<std::string>(4097, "/WX")).has_value(), "MSVC link argument limits were ignored");
    const std::vector<std::string> ordered{"/OPT:REF", "/OPT:NOREF", "/WX", "/WX:NO"};
    auto preserved = ordered;
    require(!validate_msvc_native_link_options(preserved) && preserved == ordered, "MSVC link tuning was reordered or rewritten");
    n::NativeBuildControls controls;
    controls.emit = n::parse_native_artifact_selection("object").kinds;
    controls.compilerArguments = {"/I", "include directory", "/DVALUE=41", "/W4"};
    const auto validate = [&](SanitizerMode mode = SanitizerMode::None) {
      return n::native_toolchain_build_controls_issue(controls, mode, "msvc");
    };
    require(validate().empty(), "MSVC compiler controls were interpreted with the GNU command dialect");
    controls.linkerArguments = {"/OPT:REF"};
    require(validate().find("final") != std::string::npos, "object-only emission silently ignored linker arguments");
    controls.emit = n::parse_native_artifact_selection("artifact").kinds;
    require(validate().empty(), "MSVC final-artifact tuning was rejected by argument admission");
    controls.linkerArguments = {"/OUT:escaped.exe"};
    require(validate().find("MSVC link option") != std::string::npos, "raw MSVC linker output escaped Engine publication policy");
    controls.linkerArguments.clear(); controls.compilerArguments = {"/Foescaped.obj"};
    require(!validate().empty(), "raw MSVC compiler output escaped Engine publication policy");
    controls.compilerArguments = {"/fsanitize=address"};
    require(validate().find("conflicts") != std::string::npos && validate(SanitizerMode::Address).empty(),
        "MSVC sanitizer argument contradicted the selected diagnostic policy");
    for (const auto mode : {SanitizerMode::Thread, SanitizerMode::Undefined, SanitizerMode::AddressUndefined, static_cast<SanitizerMode>(999)})
      require(validate(mode).find("unsupported") != std::string::npos, "unsupported MSVC sanitizer mode became an ordinary build");
    controls.compilerArguments = {"-DVALUE=41"}; controls.linkerArguments = {"-Wl,--as-needed"};
    require(n::native_toolchain_build_controls_issue(controls, SanitizerMode::None, "gcc").empty() &&
        n::native_toolchain_build_controls_issue(controls, SanitizerMode::None, "clang").empty() &&
        !validate().empty(), "compiler dialect dispatch lost GNU compatibility or translated GNU link flags into MSVC");
    require(n::native_toolchain_build_controls_issue({}, SanitizerMode::None, "unknown").find("dialect") != std::string::npos,
        "unknown command dialect silently became GNU");
    const auto unopened = std::filesystem::temp_directory_path() / ("vix invalid policy " +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    for (const auto *family : {"gcc", "clang", "apple-clang", "msvc"})
    {
      n::NativeToolchainIdentity toolchain;
      toolchain.compilerFamily = family;
      toolchain.compilerTarget = std::string_view{family} == "msvc" ? "x86_64-pc-windows-msvc" : "x86_64-linux-gnu";
      const auto rejected = n::plan_native_project({}, unopened, unopened / "build", "tool-must-not-run", "unobserved",
          "invalid-profile", SanitizerMode::None, std::nullopt, {}, {}, std::nullopt, nullptr, nullptr, nullptr,
          nullptr, nullptr, n::NativeBuildRole::target, nullptr, {}, nullptr, &toolchain);
      require(!rejected.valid() && rejected.issues.size() == 1 &&
          rejected.issues.front().find("native compilation policy") != std::string::npos &&
          rejected.tasks.empty() && !std::filesystem::exists(unopened),
          "invalid profile reached source, tool, SDK or output preparation before policy admission");
    }
    std::cout << checks << " MSVC native argument admission checks passed; no tool or SDK was executed\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
