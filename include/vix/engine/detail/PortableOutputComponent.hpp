#ifndef VIX_ENGINE_DETAIL_PORTABLE_OUTPUT_COMPONENT_HPP
#define VIX_ENGINE_DETAIL_PORTABLE_OUTPUT_COMPONENT_HPP

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>

namespace vix::engine::native::detail
{
  // Shared lexical output-name policy. This performs no filesystem lookup,
  // case normalization of stored paths, or access authorization.
  inline std::optional<std::string_view> portable_output_component_issue(std::string_view component)
  {
    if (component.empty() || component.back() == '.' || component.back() == ' ' ||
        component.find_first_of("<>\"|?*:/\\") != component.npos ||
        std::any_of(component.begin(), component.end(), [](unsigned char ch) { return ch < 32 || ch == 127; }))
      return "contains a nonportable path component";
    auto upper = std::string{component};
    for (auto &ch : upper)
      if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    const auto stem = std::string_view{upper}.substr(0, upper.find('.'));
    // Windows also reserves superscript 1/2/3 in COM and LPT device names.
    // https://learn.microsoft.com/en-us/windows/win32/fileio/naming-a-file
    const bool port = stem.starts_with("COM") || stem.starts_with("LPT");
    const auto suffix = port ? stem.substr(3) : std::string_view{};
    const bool portDevice = port && ((suffix.size() == 1 && suffix.front() >= '1' && suffix.front() <= '9') ||
        suffix == "\xc2\xb9" || suffix == "\xc2\xb2" || suffix == "\xc2\xb3");
    // Console pseudo-files are opened by CreateFile rather than ordinary I/O.
    // https://learn.microsoft.com/en-us/windows/console/console-handles
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || portDevice ||
        upper == "CONIN$" || upper == "CONOUT$")
      return "contains a reserved Windows device name";
    return std::nullopt;
  }
}

#endif
