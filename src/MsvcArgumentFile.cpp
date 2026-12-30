#include "MsvcArgumentFile.hpp"
#include "WindowsArguments.hpp"
#include <vix/engine/ContentHash.hpp>
#include <fstream>
namespace vix::engine::detail
{
  MsvcArgumentFile::MsvcArgumentFile(process::Command &command, bool enabled)
  {
    if (!enabled) return;
    constexpr std::size_t limit = 16 * 1024 * 1024;
    if (command.argv.empty() || command.argv.size() > 16384)
    { issue_ = "MSVC argument transport requires an executable and at most 16384 arguments"; return; }
    std::vector<std::string> quotedArguments;
    std::size_t bytes = 0;
    for (std::size_t index = 0; index < command.argv.size(); ++index)
    {
      const auto &argument = command.argv[index];
      if (index && argument.starts_with('@'))
      { issue_ = "nested or externally supplied MSVC response files are not admitted"; return; }
      const auto quoted = quote_windows_argument<char>(argument, true);
      const auto decoded = quoted ? parse_windows_arguments(*quoted, 32767, 1) : std::nullopt;
      if (!decoded || decoded->size() != 1 || decoded->front() != argument)
      { issue_ = "MSVC response argument has invalid encoding, controls or quoting"; return; }
      if (quoted->size() + 1 > limit - bytes)
      { issue_ = "MSVC arguments exceed their bounded 16 MiB transport budget"; return; }
      bytes += quoted->size() + 1; quotedArguments.push_back(*quoted);
    }
    // UTF-16 cannot exceed UTF-8's byte length. Count the actual escaped
    // arguments conservatively, including separators, before native execution.
    if (bytes <= 32766) return;
    std::string contents{"\xef\xbb\xbf"};
    for (std::size_t index = 1; index < quotedArguments.size(); ++index)
    {
      const auto &quoted = quotedArguments[index];
      if (quoted.size() + 1 > limit - contents.size())
      { issue_ = "MSVC response contents exceed 16 MiB"; return; }
      contents += quoted; contents.push_back('\n');
    }
    directory_ = std::make_unique<native::detail::CompilerToolQueryDirectory>();
    if (directory_->path.empty()) { issue_ = "cannot claim an isolated MSVC response directory"; return; }
    std::error_code error;
    std::filesystem::permissions(directory_->path, std::filesystem::perms::owner_all,
        std::filesystem::perm_options::replace, error);
    if (error) { issue_ = "cannot protect the MSVC response directory: " + error.message(); return; }
    file_ = directory_->path / "arguments.rsp";
    std::ofstream output(file_, std::ios::binary | std::ios::trunc);
    output.write(contents.data(), static_cast<std::streamsize>(contents.size())); output.close();
    if (!output) { issue_ = "cannot write the complete MSVC response file"; return; }
    digest_ = sha256_hex(contents);
    if (!validate()) return;
    const auto path = file_.u8string();
    command.argv = {command.argv.front(), "@" + std::string{path.begin(), path.end()}};
  }
  bool MsvcArgumentFile::validate()
  {
    if (!issue_.empty()) return false;
    if (!directory_) return true;
    std::error_code error;
    const auto state = std::filesystem::symlink_status(file_, error);
    if (error || state.type() != std::filesystem::file_type::regular ||
        sha256_file_bounded(file_, 16 * 1024 * 1024) != std::optional{digest_})
    { issue_ = "owned MSVC response contents changed or became unavailable"; return false; }
    return true;
  }
}
