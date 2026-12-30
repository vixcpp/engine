#ifndef VIX_ENGINE_COMPILER_TARGET_NAME_HPP
#define VIX_ENGINE_COMPILER_TARGET_NAME_HPP
#include <algorithm>
#include <charconv>
#include <optional>
#include <string_view>
#include <utility>

namespace vix::engine::native::detail
{
  // Literal target spelling, not an ABI parser or a compatibility claim.
  inline bool valid_compiler_target_name(std::string_view value) noexcept
  {
    return !value.empty() && value.size() <= 256 && value.front() != '-' &&
        value.back() != '-' && value.find('-') != value.npos &&
        value.find("--") == value.npos && std::all_of(value.begin(), value.end(), [](char c) {
          return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == '+';
        });
  }

  // Precondition: a syntactically valid target spelling. Borrowed views never
  // escape the comparison that uses them.
  inline auto compiler_target_name_parts(std::string_view value) noexcept
  {
    const auto first = value.find('-');
    auto suffix = value.substr(first + 1);
    const auto next = suffix.find('-');
    if (next != suffix.npos)
    {
      const auto token = suffix.substr(0, next);
      if (token == "unknown" || token == "none" || token == "pc" || token == "apple" || token == "w64")
        suffix.remove_prefix(next + 1);
    }
    return std::pair{value.substr(0, first + 1), suffix};
  }

  // Engine's existing nominal equivalence omits one conventional vendor token.
  // CPU variants, OS versions, Android API and WASI environment stay exact.
  inline bool compiler_target_names_equivalent(std::string_view left, std::string_view right) noexcept
  {
    return valid_compiler_target_name(left) && valid_compiler_target_name(right) &&
        compiler_target_name_parts(left) == compiler_target_name_parts(right);
  }

  // Call after identifying an Android target; this is its nominal API suffix,
  // not an authentication of SDK headers, libraries or device availability.
  inline std::optional<unsigned> android_target_api(std::string_view target) noexcept
  {
    const auto marker = target.rfind("android");
    if (marker == target.npos) return std::nullopt;
    auto version = target.substr(marker + 7);
    if (version.starts_with("eabi")) version.remove_prefix(4);
    unsigned api = 0;
    const auto parsed = std::from_chars(version.data(), version.data() + version.size(), api);
    if (version.empty() || parsed.ec != std::errc{} || parsed.ptr != version.data() + version.size() || api == 0) return std::nullopt;
    return api;
  }
}
#endif
