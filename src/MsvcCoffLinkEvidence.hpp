#ifndef VIX_ENGINE_MSVC_COFF_LINK_EVIDENCE_HPP
#define VIX_ENGINE_MSVC_COFF_LINK_EVIDENCE_HPP
#include "WindowsArguments.hpp"
#include <vix/engine/NativeLinkOptions.hpp>
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vix::engine::native::detail
{
  struct MsvcCoffLinkEvidence
  {
    // Ordered evidence, including duplicates. Archive member selection remains
    // the linker's responsibility; this is not a symbol-resolution engine.
    std::vector<std::string> defaultLibraries, suppressedLibraries, arguments;
    bool suppressAllDefaultLibraries{false}, hasExports{false};
    std::optional<bool> addressRuntimeInference{};
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty(); }
  };
  inline std::string msvc_link_option_upper(std::string_view text)
  {
    std::string result{text};
    for (auto &value : result) if (value >= 'a' && value <= 'z') value = static_cast<char>(value - 'a' + 'A');
    if (result.starts_with('-')) result.front() = '/';
    return result;
  }
  // A bounded interpretation of COFF .drectve data already owned by the
  // artifact reader. No filesystem access, process, shell or library search.
  // Inputs/output controls outside this grammar must be admitted explicitly,
  // never passed through merely because they came from a compiled object.
  inline MsvcCoffLinkEvidence interpret_msvc_coff_link_evidence(const std::vector<std::string> &sections)
  {
    MsvcCoffLinkEvidence result;
    const auto reject = [&](std::size_t section, std::string_view reason) {
      result.issue = "unsupported or malformed COFF linker directive in section " + std::to_string(section + 1) + ": " + std::string{reason};
    };
    if (sections.size() > 4096) { reject(4096, "more than 4096 directive sections"); return result; }
    std::size_t bytes = 0;
    for (std::size_t section = 0; section < sections.size(); ++section)
    {
      auto text = std::string_view{sections[section]};
      if (text.size() > 1024 * 1024 - bytes) { reject(section, "more than 1 MiB of directive data"); return result; }
      bytes += text.size();
      if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
      const auto parsed = vix::engine::detail::parse_windows_arguments(text, 32767, 8192);
      if (!parsed || parsed->size() > 8192 - result.arguments.size())
      { reject(section, "invalid encoding/quoting or excessive argument data"); return result; }
      for (const auto &argument : *parsed)
      {
        const auto option = msvc_link_option_upper(argument);
        const auto value = std::string_view{argument}.substr(argument.find(':') == argument.npos ? argument.size() : argument.find(':') + 1);
        if (option.starts_with("/DEFAULTLIB:") || option.starts_with("/NODEFAULTLIB:"))
        {
          if (value.empty() || value.size() > 4096 || value.starts_with('@') || value.find('"') != value.npos)
          { reject(section, "invalid default-library reference"); return result; }
          (option.starts_with("/DEFAULTLIB:") ? result.defaultLibraries : result.suppressedLibraries).emplace_back(value);
        }
        else if (option == "/NODEFAULTLIB") result.suppressAllDefaultLibraries = true;
        else if (option == "/INFERASANLIBS" || option == "/INFERASANLIBS:NO")
        {
          const bool requested = option == "/INFERASANLIBS";
          if (result.addressRuntimeInference && *result.addressRuntimeInference != requested)
          { reject(section, "contradictory sanitizer runtime inference evidence"); return result; }
          result.addressRuntimeInference = requested;
        }
        else if (option.starts_with("/EXPORT:") || option.starts_with("/INCLUDE:") ||
            option.starts_with("/ALTERNATENAME:") || option.starts_with("/FAILIFMISMATCH:"))
        {
          if (value.empty() || value.size() > 4096 ||
              ((option.starts_with("/ALTERNATENAME:") || option.starts_with("/FAILIFMISMATCH:")) &&
                  (value.find('=') == value.npos || value.starts_with('=') || value.ends_with('='))))
          { reject(section, "invalid symbol/export/compatibility evidence"); return result; }
          result.hasExports = result.hasExports || option.starts_with("/EXPORT:");
        }
        else if (validate_msvc_native_link_options({argument}))
        { reject(section, "unadmitted option at argument " + std::to_string(result.arguments.size() + 1)); return result; }
        result.arguments.push_back(argument);
      }
    }
    return result;
  }
}
#endif
