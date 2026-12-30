#ifndef VIX_ENGINE_NATIVE_LINK_OPTIONS_HPP
#define VIX_ENGINE_NATIVE_LINK_OPTIONS_HPP

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace vix::engine
{
  struct NativeLinkOptionIssue
  {
    std::size_t argument{0};
    std::string message;
  };

  // Native link receipts bind declared target inputs. Raw GNU driver options
  // may tune that link, but cannot introduce an unobserved file/search/script
  // dependency or replace the artifact/publication mode. No process or I/O.
  [[nodiscard]] std::optional<NativeLinkOptionIssue> validate_gnu_native_link_options(
      const std::vector<std::string> &arguments);
  // MSVC LINK tuning only. Tool/target selection, output files, incremental
  // databases and undeclared library/script inputs remain Engine-controlled.
  // This validates argument syntax, not the selected SDK/linker's capabilities.
  [[nodiscard]] std::optional<NativeLinkOptionIssue> validate_msvc_native_link_options(
      const std::vector<std::string> &arguments);
}
#endif
