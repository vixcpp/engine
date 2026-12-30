#include "../src/MsvcCompilerFacts.hpp"
#include "../src/CompilerToolQueryDirectory.hpp"
#include "Utf8TestMain.hpp"
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/Process.hpp>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace d = n::detail;
namespace
{
  unsigned checks = 0;
  void require(bool value, const std::string &message) { ++checks; if (!value) throw std::runtime_error(message); }
  std::string fixture(std::string_view architecture = "x86_64", std::string_view language = "cxx")
  {
    return "VIX_NATIVE_MSVC_FACT:msc=1942\r\nVIX_NATIVE_MSVC_FACT:version=194234433\r\n"
        "VIX_NATIVE_MSVC_FACT:vendor=msvc\r\nVIX_NATIVE_MSVC_FACT:vendor-major=0\r\n"
        "VIX_NATIVE_MSVC_FACT:vendor-minor=0\r\nVIX_NATIVE_MSVC_FACT:vendor-patch=0\r\n"
        "VIX_NATIVE_MSVC_FACT:architecture=" + std::string{architecture} + "\r\nVIX_NATIVE_MSVC_FACT:pointer=" +
        (architecture == "i686" ? "4" : "8") + "\r\nVIX_NATIVE_MSVC_FACT:long=4\r\n"
        "VIX_NATIVE_MSVC_FACT:bits=8\r\nVIX_NATIVE_MSVC_FACT:order=little\r\n"
        "VIX_NATIVE_MSVC_FACT:stl=143\r\nVIX_NATIVE_MSVC_FACT:stl-update=202411L\r\n"
        "VIX_NATIVE_MSVC_FACT:dynamic-crt=1\r\nVIX_NATIVE_MSVC_FACT:debug-crt=0\r\n"
        "VIX_NATIVE_MSVC_FACT:windows-minimum=0x0A00\r\nVIX_NATIVE_MSVC_FACT:language=" + std::string{language} +
        "\r\nVIX_NATIVE_MSVC_FACT:language-level=" + (language == "c" ? "201710L" : "202002L") + "\r\n";
  }
}
int engine_test_main(int argc, char **argv)
{
  try
  {
    const auto parse = [](std::string_view text) { return d::parse_msvc_compiler_facts(text, n::NativeLanguage::cxx, n::NativeToolchainProbeMode::standard_library); };
    auto original = fixture(); const auto facts = parse(original);
    require(facts && facts->version == "msvc-194234433" && facts->vendor == "msvc" &&
        facts->target == "x86_64-pc-windows-msvc" && facts->standardLibrary == "msvc-stl" &&
        facts->layout.pointerBytes == 8 && facts->layout.longBytes == 4 && facts->layout.byteOrder == "little", "MSVC fixture facts were lost or replaced by host assumptions");
    for (const auto architecture : {"x86_64", "i686", "aarch64"})
      require(parse(fixture(architecture)).has_value(), "a supported conventional Windows architecture was rejected");
    for (const auto language : {n::NativeLanguage::c, n::NativeLanguage::cxx})
    {
      const auto source = d::msvc_compiler_probe_source(language, n::NativeToolchainProbeMode::standard_library);
      require(source.find("#include <windows.h>") != source.npos && source.find("int vix_native_compiler_metadata_probe") != source.npos,
          "standard-library probe did not require its Windows SDK or produce a compilable translation unit");
      const auto only = d::msvc_compiler_probe_source(language, n::NativeToolchainProbeMode::compiler_only);
      require(only.find("#include") == only.npos, "compiler-only observation silently required an SDK");
    }
    for (const auto &[field, value] : std::initializer_list<std::pair<std::string_view, std::string_view>>{
        {"msc", "1930"}, {"version", "99999999999999999999999"}, {"vendor", "unknown"}, {"architecture", "arm64ec"},
        {"pointer", "4"}, {"long", "8"}, {"bits", "16"}, {"order", "big"}, {"stl", "0"},
        {"dynamic-crt", "2"}, {"debug-crt", "2"}, {"windows-minimum", "0x10000"}, {"language", "c"}, {"vendor-major", "1"},
        {"stl-update", "202411LLL"}, {"stl-update", "202411+1"}, {"stl-update", "202411ULU"}, {"stl-update", "202411lL"},
        {"language-level", "201703L"}, {"language-level", "0"}})
    {
      auto broken = original; const auto begin = broken.find(std::string{field} + '=') + field.size() + 1;
      broken.replace(begin, broken.find('\r', begin) - begin, value);
      require(!parse(broken), "malformed or contradictory MSVC fact accepted: " + std::string{field});
    }
    require(!parse("") && !parse("ordinary compiler output") && !parse(std::string(1024 * 1024 + 1, 'x')) &&
        !parse(original + "VIX_NATIVE_MSVC_FACT:pointer=8\n") && !parse(original + "VIX_NATIVE_MSVC_FACT:unknown=1\n"),
        "empty, oversized, duplicated or unknown facts produced a certified compiler identity");
    require(!parse(std::string(16385, 'x') + '\n' + original), "oversized compiler evidence line bypassed the limit");
    require(parse(" #pragma message(\"VIX_NATIVE_MSVC_FACT:bogus=0\")\n" + original).has_value(),
        "a source excerpt was interpreted as an emitted compiler fact");
    for (auto offset = original.find('\n'); offset != original.npos; offset = original.find('\n', offset + 1))
      if (offset + 1 < original.size()) require(!parse(std::string_view{original}.substr(0, offset)), "an incomplete set of compiler facts was certified");
    auto owned = parse(original); original.assign(original.size(), 'x');
    require(owned && owned->target == "x86_64-pc-windows-msvc", "parsed compiler facts borrow destroyed evidence");
    std::vector<std::future<bool>> jobs;
    for (unsigned index = 0; index < 4; ++index)
      jobs.push_back(std::async(std::launch::async, [&] { return parse(fixture())->material == facts->material; }));
    for (auto &job : jobs) require(job.get(), "independent compiler fact analysis shares mutable state");
    if (argc == 2)
    {
      // This is real Clang compilation to COFF on the available host, not an
      // MSVC/Windows SDK or Windows execution qualification.
      d::CompilerToolQueryDirectory temporary;
      require(!temporary.path.empty(), "cannot claim isolated compiler fact fixture");
      for (const auto language : {n::NativeLanguage::c, n::NativeLanguage::cxx})
      {
        const auto source = temporary.path / (language == n::NativeLanguage::c ? "probe.c" : "probe.cpp");
        const auto output = temporary.path / "probe.obj";
        {
          std::ofstream file(source);
          file << d::msvc_compiler_probe_source(language, n::NativeToolchainProbeMode::compiler_only)
               << "\n#if VIX_NATIVE_TEST_ENV != 2\n#error MSVC environment argument priority or number-sign interpretation changed\n#endif\n";
          file.close(); require(file.good(), "cannot write owned compiler probe");
        }
        for (const auto target : {"x86_64-pc-windows-msvc", "i686-pc-windows-msvc", "aarch64-pc-windows-msvc"})
        {
          vix::engine::process::Command command;
          command.argv = {argv[1], "--driver-mode=cl", "--target=" + std::string{target}, "/nologo", "/c", "/MD", "/utf-8",
              language == n::NativeLanguage::c ? "/std:c17" : "/std:c++20", "/Foprobe.obj", source.filename().string()};
          command.workingDirectory = temporary.path; command.mergeStdErr = false;
          command.environment = {{"CL", "/DVIX_NATIVE_TEST_ENV#1"}, {"_CL_", "/DVIX_NATIVE_TEST_ENV#2"}};
          vix::engine::process::ObservationOptions options;
          options.standardInput = std::string_view{}; options.timeout = std::chrono::seconds{15}; options.retainedBytes = 1024 * 1024;
          options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
          const auto evidence = vix::engine::process::observe(command, options);
          require(evidence.started && evidence.exitCode == 0 && evidence.evidenceComplete && evidence.captureComplete &&
              !evidence.interrupted && !evidence.timedOut, "real Clang COFF probe failed: " + evidence.stderrEvidence);
          const auto actual = d::parse_msvc_compiler_facts(evidence.stdoutEvidence + evidence.stderrEvidence, language, n::NativeToolchainProbeMode::compiler_only);
          require(actual && actual->vendor == "clang" && actual->target == target && actual->standardLibrary == "unknown", "real compiler facts failed or invented an available Windows SDK");
          n::NativeToolchainIdentity observed;
          observed.compilerFamily = "msvc"; observed.compilerTarget = actual->target; observed.dataLayout = actual->layout;
          require(n::native_toolchain_matches(observed, n::native_source_platform_from_compiler_target(target)),
              "common metadata admission rejected actual MSVC-compatible compiler facts");
          const auto machine = n::inspect_native_artifact(output);
          require(machine.valid() && machine.machineEvidenceComplete && !machine.archive && machine.machines.size() == 1 &&
              machine.machines.front().format == n::NativeObjectFormat::coff &&
              machine.machines.front().pointerBytes == actual->layout.pointerBytes &&
              n::native_artifact_target_issue(machine, n::native_source_platform_from_compiler_target(target)).empty(),
              "the actual COFF machine contradicts compiler facts");
          fs::remove(output);
        }
      }
    }
    std::cout << checks << " MSVC-compatible compiler fact checks passed\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
