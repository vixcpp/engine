#ifndef VIX_ENGINE_NATIVE_ENVIRONMENT_VALUE_HPP
#define VIX_ENGINE_NATIVE_ENVIRONMENT_VALUE_HPP
#include <vix/env/GetNative.hpp>
#include <vix/engine/ContentHash.hpp>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace vix::engine::native::detail
{
  // Process arguments and explicit environment blocks use UTF-8 on Windows.
  // Read the authoritative Unicode OS value before crossing that boundary.
  // POSIX values remain bytes; no locale conversion or environment mutation.
  inline std::optional<std::string> inherited_environment_value(std::string_view name)
  {
    const auto value = vix::env::get_native(name);
    if (!value)
    {
      if (value.error().code() == vix::error::ErrorCode::NotFound) return std::nullopt;
      throw std::runtime_error("cannot acquire native tool environment variable: " + std::string{name});
    }
#ifdef _WIN32
    const auto bytes = std::filesystem::path{value.value()}.u8string();
    return std::string{bytes.begin(), bytes.end()};
#else
    return value.value();
#endif
  }
  inline std::filesystem::path native_environment_path(std::string_view value)
  {
#ifdef _WIN32
    return std::filesystem::path{std::u8string{value.begin(), value.end()}};
#else
    return std::filesystem::path{value};
#endif
  }
  inline std::string inherited_environment_identity(std::string_view name)
  {
    const auto value = inherited_environment_value(name);
    return vix::engine::sha256_hex(value ? "present:" + *value : "absent");
  }
}
#endif
