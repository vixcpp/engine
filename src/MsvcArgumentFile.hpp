#ifndef VIX_ENGINE_MSVC_ARGUMENT_FILE_HPP
#define VIX_ENGINE_MSVC_ARGUMENT_FILE_HPP
#include <vix/engine/Process.hpp>
#include "CompilerToolQueryDirectory.hpp"
#include <memory>
#include <string>
namespace vix::engine::detail
{
  // Operation-owned physical transport, never another persistent input/cache.
  // Logical arguments have already passed native admission and remain intact
  // in the task. No shell expansion or externally supplied response files.
  class MsvcArgumentFile
  {
    std::unique_ptr<native::detail::CompilerToolQueryDirectory> directory_;
    std::filesystem::path file_;
    std::string digest_, issue_;
  public:
    explicit MsvcArgumentFile(process::Command &command, bool enabled);
    [[nodiscard]] const std::string &issue() const noexcept { return issue_; }
    [[nodiscard]] bool validate();
  };
}
#endif
