#ifndef VIX_ENGINE_NATIVE_MACRO_DEFINITION_HPP
#define VIX_ENGINE_NATIVE_MACRO_DEFINITION_HPP
#include <cstddef>
#include <optional>
#include <string_view>
namespace vix::engine::native::detail
{
  inline constexpr bool native_macro_space(char c) noexcept
  { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }
  inline std::string_view trim_native_macro_space(std::string_view value) noexcept
  {
    while (!value.empty() && native_macro_space(value.front())) value.remove_prefix(1);
    while (!value.empty() && native_macro_space(value.back())) value.remove_suffix(1);
    return value;
  }
  // Recognize reserved ASCII macro identities without changing literal argv.
  // Function-like definitions still name the same preprocessing identifier.
  inline std::optional<std::string_view> native_macro_identifier(std::string_view value) noexcept
  {
    value = trim_native_macro_space(value);
    const auto first = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
    if (value.empty() || !first(value.front())) return std::nullopt;
    std::size_t end = 1;
    while (end < value.size() && (first(value[end]) || (value[end] >= '0' && value[end] <= '9'))) ++end;
    // Extended identifiers are different macro names, not reserved ASCII
    // prefixes. Leave their interpretation to the selected compiler.
    if (end < value.size() && (value[end] == '$' || value[end] == '\\' ||
        static_cast<unsigned char>(value[end]) >= 128)) return std::nullopt;
    return value.substr(0, end);
  }
  // Command-line replacement text only: never evaluate preprocessing expressions
  // or inspect a source file. A function-like definition is not a scalar value.
  inline std::optional<std::string_view> native_macro_value(std::string_view definition,
      std::string_view identifier) noexcept
  {
    definition = trim_native_macro_space(definition);
    if (native_macro_identifier(definition) != identifier) return std::nullopt;
    const auto suffix = trim_native_macro_space(definition.substr(identifier.size()));
    if (suffix.empty()) return "1";
    if (suffix.front() == '=') return trim_native_macro_space(suffix.substr(1));
    return "unsupported macro shape";
  }
}
#endif
