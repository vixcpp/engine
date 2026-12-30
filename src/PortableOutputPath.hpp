#ifndef VIX_ENGINE_PORTABLE_OUTPUT_PATH_HPP
#define VIX_ENGINE_PORTABLE_OUTPUT_PATH_HPP
#include <vix/engine/NativeValidation.hpp>
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
namespace vix::engine::native::detail
{
  // Manifest paths have '/' separators and UTF-8 bytes on every host. This
  // lexical policy does not perform filesystem lookup or authorize access.
  inline std::optional<std::string_view> portable_output_component_issue(std::string_view component)
  {
    if (component.empty() || component.back() == '.' || component.back() == ' ' ||
        component.find_first_of("<>\"|?*") != component.npos ||
        std::any_of(component.begin(), component.end(), [](unsigned char ch) { return ch < 32 || ch == 127; }))
      return "contains a nonportable path component";
    auto stem = std::string{component.substr(0, component.find('.'))};
    for (auto &ch : stem) if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
        (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem.back() >= '1' && stem.back() <= '9'))
      return "contains a reserved Windows device name";
    return std::nullopt;
  }
  inline std::optional<std::string_view> portable_output_path_issue(std::string_view value)
  {
    if (value.empty() || value == "." || normalize_project_relative_path(value) != value)
      return "must be a normalized relative path";
    for (std::size_t begin = 0; begin < value.size();)
    {
      const auto slash = value.find('/', begin);
      const auto component = value.substr(begin, slash == value.npos ? value.size() - begin : slash - begin);
      begin = slash == value.npos ? value.size() : slash + 1;
      if (const auto issue = portable_output_component_issue(component)) return issue;
    }
    return std::nullopt;
  }
}
#endif
