#ifndef VIX_ENGINE_NATIVE_FEATURE_NAMES_HPP
#define VIX_ENGINE_NATIVE_FEATURE_NAMES_HPP
#include <algorithm>
#include <string_view>
namespace vix::engine::native::detail
{
  inline bool valid_feature_name(std::string_view name) noexcept
  {
    return !name.empty() && name.size() <= 128 &&
        std::all_of(name.begin(), name.end(), [](char ch) {
          return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        });
  }
}
#endif
