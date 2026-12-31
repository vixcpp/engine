#ifndef VIX_ENGINE_PORTABLE_OUTPUT_PATH_HPP
#define VIX_ENGINE_PORTABLE_OUTPUT_PATH_HPP
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/detail/PortableOutputComponent.hpp>
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
namespace vix::engine::native::detail
{
  // Manifest paths have '/' separators and UTF-8 bytes on every host. This
  // lexical policy does not perform filesystem lookup or authorize access.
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
