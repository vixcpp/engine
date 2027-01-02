#include "../src/PublicationInputAliases.hpp"
#include <chrono>
#include <fstream>
#include <stdexcept>

namespace fs = std::filesystem;
using vix::engine::InputFingerprintSession;
using vix::engine::native::detail::PublicationInputAliases;
namespace
{
  void require(bool value, const char *message)
  { if (!value) throw std::runtime_error(message); }
  void write(const fs::path &path, std::string_view text)
  { std::ofstream file(path, std::ios::binary); file << text; require(file.good(), "cannot write alias fixture"); }
  struct Fixture
  {
    fs::path root, output, input;
    Fixture()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix publication input aliases " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { root = candidate; break; }
      }
      require(!root.empty(), "cannot claim isolated alias fixture");
      output = root / "owned archive.a"; input = root / "imported archive.a";
      write(output, "original archive bytes"); fs::create_hard_link(output, input);
    }
    ~Fixture()
    {
      std::error_code ignored;
      fs::permissions(input, fs::perms::owner_write, fs::perm_options::add, ignored);
      ignored.clear(); fs::remove_all(root, ignored);
    }
  };
}

int main()
{
  {
    Fixture f; std::string issue; InputFingerprintSession inputs;
    const auto old = inputs.file_observation_identity(f.input); require(old.has_value(), "missing native alias observation");
    const auto original = std::make_shared<const std::map<fs::path, std::string>>(
        std::map<fs::path, std::string>{{f.input, *old}});
    PublicationInputAliases aliases; require(aliases.capture({f.input}, {f.output}, issue), "cannot capture owned alias");
    require(aliases.translate(original) == original, "unverified alias changed accepted observations");
    // Model only the publisher's unlink here. End-to-end native ownership
    // regressions exercise the actual atomic replacement and linked behavior.
    fs::remove(f.output);
    require(aliases.verify(issue), "owned hardlink retirement rejected unchanged input bytes");
    const auto translated = aliases.translate(original);
    require(translated->at(f.input) == inputs.file_observation_identity(f.input) && translated != original,
        "verified owned transition did not retain its fresh metadata witness");
    fs::remove(f.input); write(f.input, "modified archive bytes");
    require(!aliases.verify(issue) && aliases.translate(original) == original,
        "a failed repeated verification retained an earlier successful witness");
  }
  for (const auto mutation : {"bytes", "binding", "extra-link", "no-unlink", "mode"})
  {
    Fixture f; std::string issue; PublicationInputAliases aliases;
    require(aliases.capture({f.input}, {f.output}, issue), "cannot capture negative alias control");
    const auto time = fs::last_write_time(f.input);
    if (std::string_view{mutation} != "no-unlink") fs::remove(f.output);
    if (std::string_view{mutation} == "bytes")
    {
#ifdef _WIN32
      // The existing Windows content lease prevents in-place writers. Prove
      // that exact denial instead of treating an arbitrary I/O error as proof.
      const auto writer = CreateFileW(f.input.c_str(), GENERIC_WRITE,
          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
      const auto error = GetLastError();
      if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
      require(writer == INVALID_HANDLE_VALUE && error == ERROR_SHARING_VIOLATION,
          "Windows publication input lease did not prevent an in-place writer");
      require(aliases.verify(issue), "prevented Windows writer invalidated unchanged input bytes");
      continue;
#else
      write(f.input, "modified archive bytes"); fs::last_write_time(f.input, time);
#endif
    }
    else if (std::string_view{mutation} == "binding")
    { fs::remove(f.input); write(f.input, "original archive bytes"); fs::last_write_time(f.input, time); }
    else if (std::string_view{mutation} == "extra-link") fs::create_hard_link(f.input, f.root / "unowned link.a");
    else if (std::string_view{mutation} == "mode")
      fs::permissions(f.input, fs::perms::owner_write, fs::perm_options::remove);
    if (aliases.verify(issue)) throw std::runtime_error(
        std::string{"an unrelated input mutation was certified as owned publication: "} + mutation);
  }
  {
    Fixture f; const auto second = f.root / "second owned archive.a"; fs::create_hard_link(f.output, second);
    std::string issue; PublicationInputAliases aliases;
    require(aliases.capture({f.input}, {f.output, second}, issue), "cannot capture multiple owned links");
    fs::remove(f.output); fs::remove(second);
    require(aliases.verify(issue), "multiple owned replacements lost their exact link-count proof");
  }
#ifndef _WIN32
  {
    Fixture f; const auto logical = f.root / "logical input.a"; fs::create_symlink(f.input.filename(), logical);
    std::string issue; PublicationInputAliases aliases;
    require(aliases.capture({logical}, {f.output}, issue), "cannot capture logical imported hardlink");
    fs::remove(f.output);
    require(aliases.verify(issue), "unchanged symlink to an independent imported hardlink was rejected");
  }
#endif
}
