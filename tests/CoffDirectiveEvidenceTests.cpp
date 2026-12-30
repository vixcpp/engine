#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/Process.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include "../src/MsvcCoffLinkEvidence.hpp"
#include "../src/MsvcNativeLinkInputs.hpp"
#include "Utf8TestMain.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message)
  { ++checks; if (!value) throw std::runtime_error(message); }
  void number(std::string &bytes, std::size_t offset, std::uint64_t value, unsigned count)
  { for (unsigned index = 0; index < count; ++index) bytes.at(offset + index) = static_cast<char>((value >> (index * 8)) & 255); }
  std::string object(std::string_view evidence, bool big = false, bool indirect = false)
  {
    const std::size_t table = big ? 56u : 20u;
    std::string bytes(table + 40, '\0');
    if (big)
    {
      number(bytes, 2, 0xffff, 2); number(bytes, 4, 2, 2); number(bytes, 6, 0x8664, 2); number(bytes, 44, 1, 4);
      bytes.replace(12, 16, "\xc7\xa1\xba\xd1\xee\xba\xa9\x4b\xaf\x20\xfa\xf6\x6a\xa4\xdc\xb8", 16);
    }
    else { number(bytes, 0, 0x8664, 2); number(bytes, 2, 1, 2); }
    bytes.replace(table, indirect ? 2u : 8u, indirect ? "/4" : ".drectve");
    number(bytes, table + 16, evidence.size(), 4); number(bytes, table + 20, bytes.size(), 4);
    number(bytes, table + 36, 0x100a00, 4);
    bytes += evidence;
    if (indirect)
    {
      number(bytes, big ? 48u : 8u, bytes.size(), 4);
      const auto begin = bytes.size(); bytes.append(4, '\0'); bytes.append(".drectve", 8); bytes.push_back('\0');
      number(bytes, begin, bytes.size() - begin, 4);
    }
    return bytes;
  }
  std::string member(std::string_view bytes)
  {
    std::string header(60, ' '); header.replace(0, 9, "object.o/");
    const auto length = std::to_string(bytes.size()); header.replace(48, length.size(), length); header.replace(58, 2, "`\n");
    header += bytes; if (bytes.size() & 1u) header += '\n'; return header;
  }
  void write(const fs::path &file, std::string_view value)
  {
    std::ofstream out(file, std::ios::binary); out.write(value.data(), static_cast<std::streamsize>(value.size())); out.close();
    require(out.good(), "cannot write owned COFF fixture");
  }
  std::string path_text(const fs::path &path) { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
}
int engine_test_main(int argc, char **argv)
{
  try
  {
    n::detail::CompilerToolQueryDirectory temporary;
    require(!temporary.path.empty(), "cannot create isolated COFF evidence fixture");
    const auto file = temporary.path / "observed object.obj";
    const auto inspect = [&](std::string_view bytes) { write(file, bytes); return n::inspect_native_artifact(file); };
    const std::string evidence = " /DEFAULTLIB:\"runtime name.lib\" /FAILIFMISMATCH:\"RuntimeLibrary=MD_DynamicRelease\" /EXPORT:value";
    for (const bool big : {false, true})
      for (const bool indirect : {false, true})
      {
        const auto info = inspect(object(evidence + std::string(3, '\0'), big, indirect));
        require(info.valid() && info.coffLinkerDirectives == std::vector<std::string>{evidence},
            "COFF directive bytes, padding, ordinary/bigobj or indirect name evidence was lost");
      }
    const auto archive = inspect("!<arch>\n" + member(object(evidence)) + member(object(" /DEFAULTLIB:second.lib")) + member(object(evidence)));
    require(archive.valid() && archive.archive && archive.coffLinkerDirectives ==
        std::vector<std::string>{evidence, " /DEFAULTLIB:second.lib", evidence}, "archive directive order or duplicate evidence was lost");
    auto owned = inspect(object(evidence)); write(file, object(" /DEFAULTLIB:changed.lib"));
    require(owned.coffLinkerDirectives == std::vector<std::string>{evidence}, "COFF evidence borrows modified input bytes");
    const std::string unknown = " /unknown:data" + std::string(1, '\0') + "tail";
    require(inspect(object(unknown)).coffLinkerDirectives == std::vector<std::string>{unknown}, "unknown bytes were interpreted or silently sanitized");
    for (const bool big : {false, true})
    {
      const std::size_t table = big ? 56u : 20u;
      auto bytes = object(evidence, big); bytes.resize(table + 39);
      require(inspect(bytes).issue.find("section table") != std::string::npos, "truncated section table was certified");
      bytes = object(evidence, big); number(bytes, table + 20, 0xffffffffu, 4);
      require(inspect(bytes).issue.find("extent") != std::string::npos, "out-of-range directive offset was accepted");
      bytes = object(evidence, big); number(bytes, table + 20, table, 4);
      require(inspect(bytes).issue.find("extent") != std::string::npos, "section header was read as directive evidence");
      bytes = object(evidence, big); number(bytes, table + 16, evidence.size() + 1, 4);
      require(inspect(bytes).issue.find("extent") != std::string::npos, "partial directive bytes were accepted");
      bytes = object(evidence, big, true); bytes.back() = 'x';
      require(!inspect(bytes).valid(), "unterminated indirect section name was accepted");
      bytes = object(evidence, big, true); number(bytes, big ? 48u : 8u, 0, 4);
      require(!inspect(bytes).valid(), "missing string table was accepted");
    }
    require(!inspect(object(std::string(1024 * 1024 + 1, 'x'))).valid(), "directive byte limit was not enforced");
    std::string flood = "!<arch>\n";
    const auto empty = member(object("")); for (unsigned index = 0; index < 4097; ++index) flood += empty;
    require(inspect(flood).issue.find("inspection limit") != std::string::npos, "directive count limit was not enforced");
    auto count = object(""); number(count, 2, 65535, 2);
    require(!inspect(count).valid(), "excessive declared sections bypassed table bounds");
    if (argc == 2)
    {
      const auto source = temporary.path / "compiler evidence.cpp";
      write(source, "#pragma comment(lib, \"user supplied library.lib\")\nextern \"C\" int value(){return 41;}\n");
      for (const auto runtime : {"/MT", "/MD", "/MDd"})
        for (const auto target : {"x86_64-pc-windows-msvc", "i686-pc-windows-msvc", "aarch64-pc-windows-msvc"})
        {
          vix::engine::process::Command command;
          command.argv = {argv[1], "--driver-mode=cl", "--target=" + std::string{target}, "/nologo", "/c", runtime,
              "/Fo" + path_text(file), path_text(source)};
          command.workingDirectory = temporary.path; command.mergeStdErr = false;
          command.environment = {{"CL", ""}, {"_CL_", ""}};
          vix::engine::process::ObservationOptions options;
          options.standardInput = std::string_view{}; options.timeout = std::chrono::seconds{15}; options.retainedBytes = 1024 * 1024;
          options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
          const auto observed = vix::engine::process::observe(command, options);
          require(observed.started && observed.exitCode == 0 && observed.evidenceComplete && observed.captureComplete &&
              !observed.interrupted && !observed.timedOut, "actual Clang COFF compilation failed");
          const auto info = n::inspect_native_artifact(file);
          require(info.valid() && n::native_artifact_target_issue(info, n::native_source_platform_from_compiler_target(target)).empty(),
              "actual Clang COFF machine evidence was rejected");
          std::string all; for (const auto &section : info.coffLinkerDirectives) all += section;
          const auto expected = std::string_view{runtime} == "/MT" ? "libcmt.lib" : std::string_view{runtime} == "/MD" ? "msvcrt.lib" : "msvcrtd.lib";
          require(all.find(expected) != all.npos && all.find("user supplied library.lib") != all.npos,
              "actual compiler runtime and explicit pragma library evidence was lost");
          const auto semantic = n::detail::interpret_msvc_coff_link_evidence(info.coffLinkerDirectives);
          require(semantic.valid() && std::find(semantic.defaultLibraries.begin(), semantic.defaultLibraries.end(), expected) != semantic.defaultLibraries.end() &&
              std::find(semantic.defaultLibraries.begin(), semantic.defaultLibraries.end(), "user supplied library.lib") != semantic.defaultLibraries.end() &&
              !semantic.hasExports && !semantic.suppressAllDefaultLibraries,
              "actual compiler library evidence was not accessible through bounded semantic interpretation");
          n::NativeToolchainEnvironment closed;
          vix::engine::InputFingerprintSession inputs;
          const auto observedInputs = n::detail::observe_msvc_native_link_inputs({file}, temporary.path,
              n::native_source_platform_from_compiler_target(target), {}, inputs, &closed);
          require(observedInputs.valid() && observedInputs.files.empty() && observedInputs.operandContents.contains(file) &&
              std::find(observedInputs.potentiallyMissingLibraries.begin(), observedInputs.potentiallyMissingLibraries.end(), expected) !=
                  observedInputs.potentiallyMissingLibraries.end() &&
              std::find(observedInputs.potentiallyMissingLibraries.begin(), observedInputs.potentiallyMissingLibraries.end(), "user supplied library.lib") !=
                  observedInputs.potentiallyMissingLibraries.end(),
              "real COFF input observation confused absent SDK providers with a verified link/runtime installation");
        }
    }
    std::cout << checks << " COFF directive evidence checks passed; Windows execution NOT RUN\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
