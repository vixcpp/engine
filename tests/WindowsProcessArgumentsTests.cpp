#include "Utf8TestMain.hpp"
#include "../src/CompilerToolQueryDirectory.hpp"
#include "../src/WindowsEnvironment.hpp"
#include <vix/engine/Process.hpp>
#include <stdexcept>

namespace fs = std::filesystem;
namespace p = vix::engine::process;
namespace
{
  unsigned checks = 0;
  void require(bool value, const std::string &message) { ++checks; if (!value) throw std::runtime_error(message); }
  std::string text(const fs::path &path) { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
  std::string frame(std::string_view bytes) { return std::to_string(bytes.size()) + ':' + std::string{bytes}; }
}
int engine_test_main(int argc, char **argv)
{
  try
  {
    if (argc > 2 && std::string_view{argv[1]} == "--echo")
    {
      require(fs::equivalent(fs::current_path(), engine_test_argument_path(argv[2])), "child received a different working directory");
      std::string bytes{"cwd-ok;"};
      for (int index = 3; index < argc; ++index) bytes += frame(argv[index]);
      std::size_t sent = 0;
      while (sent < bytes.size())
      {
        DWORD count = 0;
        require(WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), bytes.data() + sent, static_cast<DWORD>(bytes.size() - sent), &count, nullptr) && count,
            "child could not write its exact argument evidence");
        sent += count;
      }
      return 0;
    }
    std::wstring module(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    require(length && length < module.size(), "cannot find Windows process fixture executable"); module.resize(length);
    vix::engine::native::detail::CompilerToolQueryDirectory temporary;
    require(!temporary.path.empty(), "cannot claim owned process argument fixture");
    const auto root = fs::canonical(temporary.path) / fs::path{u8"process \u00e9 \u76ee\u5f55"};
    fs::create_directory(root);
    const auto self = root / "process argument child.exe"; fs::copy_file(fs::path{module}, self);
    const auto unicode = text(fs::path{u8"value \u00e9 \u76ee\u5f55"});
    const std::vector<std::string> values{"", "plain", "space value", "quoted\"value", "trailing path\\", "space trailing\\",
        "backslash\\\"quote", unicode, "%PATH% & | ^ `literal`", "line\r\nvalue", "tab\tvalue"};
    p::Command command; command.argv = {text(self), "--echo", text(root)};
    command.argv.insert(command.argv.end(), values.begin(), values.end());
    command.workingDirectory = root; command.mergeStdErr = false;
    std::string expected{"cwd-ok;"}; for (const auto &value : values) expected += frame(value);
    p::ObservationOptions options; options.standardInput = std::string_view{}; options.timeout = std::chrono::seconds{5};
    options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
    const auto observed = p::observe(command, options);
    require(observed.started && observed.exitCode == 0 && observed.captureComplete && observed.evidenceComplete &&
        observed.stdoutEvidence == expected && observed.stderrEvidence.empty(), "observed Unicode Windows command changed argument data: " + observed.errorMessage);
    const auto legacy = p::execute(command);
    require(legacy.success() && legacy.output == expected, "legacy Windows command changed argument data: " + legacy.errorMessage);
    for (const auto &bad : std::vector<std::string>{"\xff", std::string{"nul\0argument", 12}, std::string(32767, 'x')})
    {
      auto invalid = command; invalid.argv.push_back(bad);
      const auto denied = p::observe(invalid, options);
      require(!denied.started && denied.processId == 0 && !denied.errorMessage.empty(), "invalid Windows arguments started a child process");
      const auto deniedLegacy = p::execute(invalid);
      require(!deniedLegacy.started && !deniedLegacy.errorMessage.empty(), "legacy Windows arguments bypassed admission");
    }
    auto excessive = command; excessive.argv.insert(excessive.argv.end(), {std::string(18000, 'a'), std::string(18000, 'b')});
    require(!p::observe(excessive, options).started, "aggregate Windows command-line limit was not checked before execution");
    auto quotedExecutable = command; quotedExecutable.argv.front() = '"' + quotedExecutable.argv.front() + '"';
    require(!p::observe(quotedExecutable, options).started, "prequoted executable escaped Engine command ownership");
    auto invalidDirectory = command; auto directory = root.native(); directory.push_back(L'\0'); directory += L"suffix";
    invalidDirectory.workingDirectory = fs::path{directory};
    require(!p::observe(invalidDirectory, options).started, "embedded NUL selected a different Windows working directory");
    std::cout << checks << " Windows process argument boundary checks passed\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
