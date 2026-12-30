#include <vix/engine/ToolIdentity.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include "../src/CompilerDriverCommand.hpp"
#include "Utf8TestMain.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace vix::engine;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message)
  { ++checks; if (!value) throw std::runtime_error(message); }
  std::string text(const fs::path &path)
  { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
  void replace_marker(const fs::path &file, char value, fs::file_time_type modified)
  {
    std::fstream output(file, std::ios::binary | std::ios::in | std::ios::out);
    output.seekp(-1, std::ios::end); output.put(value); output.close();
    require(output.good(), "cannot change owned linker identity fixture");
    fs::last_write_time(file, modified);
  }
}
int engine_test_main(int argc, char **argv)
{
  // A copied fixture fails every metadata query: selected-program identity
  // must observe bytes without running this program or a driver command.
  if (argc != 1) return 91;
  try
  {
    native::detail::CompilerToolQueryDirectory temporary;
    require(!temporary.path.empty(), "cannot claim isolated linker identity fixture");
    const auto owner = temporary.path / fs::path{u8"SDK tools \u03bb \u00e9"};
    fs::create_directory(owner);
    const auto tool = owner / fs::path{u8"selected linker \u00e9.exe"};
    fs::copy_file(fs::absolute(engine_test_argument_path(argv[0])), tool);
    { std::ofstream output(tool, std::ios::binary | std::ios::app); output.put('A');
      require(output.good(), "cannot complete owned tool fixture"); }
    const auto selected = [&](std::string_view program, std::string_view selection = {},
        const std::vector<std::string> &options = {}) {
      return linker_file_identity(program, selection, options, nullptr, owner, nullptr, nullptr, nullptr,
          false, "x86_64-pc-windows-msvc", LinkerIdentityEvidence::selected_program);
    };
    const auto quote = [](std::string_view argument) {
      std::string value{"\""};
      for (const char ch : argument) { if (ch == '\\' || ch == '"') value.push_back('\\'); value.push_back(ch); }
      return value + '"';
    };
    const auto quoted = [&](const fs::path &file) { return quote(text(file)); };
    const auto output = owner / fs::path{u8"linked image \u03bb.exe"};
    const auto reported = detail::compiler_driver_output_command(" " + quoted(tool) + " -o " + quoted(output) + "\n", output);
    require(reported && reported->front() == text(tool), "driver LINK output matching lost its UTF-8 path");
    const auto coffReported = detail::compiler_driver_output_command(" " + quoted(tool) + " " + quote("/out:" + text(output)) + "\n", output);
    require(coffReported && coffReported->front() == text(tool), "LINK-dialect output matching lost its UTF-8 path");
    const auto sysroot = detail::compiler_command_sysroot({text(tool), "--sysroot=" + text(owner)});
    require(sysroot == owner, "driver sysroot parsing changed native UTF-8 bytes");
    const auto frontend = owner / "cc1plus";
    require(detail::compiler_driver_sysroot(" " + quoted(frontend) + " -E -isysroot " + quoted(owner) + "\n") == owner,
        "compiler frontend or SDK lookup used a locale path conversion");
    const auto before = executable_file_identity(text(tool));
    require(!before.starts_with("unresolved:") && !before.starts_with("unreadable:") &&
        !before.starts_with("unstable-or-unreadable-tool:") && before.starts_with(text(tool) + "->"),
        "tool identity lost native UTF-8 path bytes or has no observed content");
    require(selected(text(tool)) == before, "direct selected linker identity queried a compiler or invented nominal trust");
    {
      InputFingerprintSession inputs;
      std::map<fs::path, std::string> observations;
      require(linker_file_identity(text(tool), {}, {}, nullptr, owner, nullptr, &inputs, &observations, false,
          "x86_64-pc-windows-msvc", LinkerIdentityEvidence::selected_program) == before && !observations.empty(),
          "selected linker identity omitted its current publication witnesses");
    }
    const auto modified = fs::last_write_time(tool); const auto size = fs::file_size(tool);
    replace_marker(tool, 'B', modified);
    require(fs::file_size(tool) == size && selected(text(tool)) != before,
        "same-size restored-time linker mutation retained its prior content identity");
    replace_marker(tool, 'A', modified);
    require(selected(text(tool)) == before, "return to identical selected linker bytes did not restore identity");
    require(selected(text(tool), "lld").starts_with("unresolved-") &&
        selected(text(tool), {}, {"-B", "untracked search"}).starts_with("unresolved-"),
        "selected-program identity accepted driver search or selection arguments");
    require(selected(text(tool.filename())).starts_with("unresolved-") &&
        selected(text(owner / ".")).starts_with("unresolved-"),
        "selected-program identity depended on an implicit tool path");
    require(selected(text(tool) + std::string{"\0escaped", 8}).starts_with("unresolved-"), "NUL tool locator bypassed selected-program admission");
    const auto missing = selected(text(owner / "missing.exe"));
    require(missing.starts_with("unresolved:") && !missing.starts_with("compiler-selected:"),
        "unavailable Windows linker received a nominal success identity");
    const auto excessive = owner / "excessive.exe";
    { std::ofstream sparse(excessive, std::ios::binary); sparse.seekp(256 * 1024 * 1024); sparse.put('x'); sparse.close();
      require(sparse.good(), "cannot write bounded executable fixture"); }
#ifndef _WIN32
    fs::permissions(excessive, fs::perms::owner_exec, fs::perm_options::add);
#endif
    require(selected(text(excessive)).starts_with("unstable-or-unreadable-tool:"),
        "selected-program identity did not enforce its streaming executable byte limit");
    require(linker_file_identity(text(tool), {}, {}, nullptr, owner, nullptr, nullptr, nullptr, false,
        {}, static_cast<LinkerIdentityEvidence>(999)).starts_with("unresolved-"),
        "unknown linker identity contract was silently accepted");
    std::cout << checks << " selected linker identity checks passed; no compiler/linker was executed\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
