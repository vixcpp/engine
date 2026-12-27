#ifndef VIX_ENGINE_NATIVE_MANIFEST_HPP
#define VIX_ENGINE_NATIVE_MANIFEST_HPP
#include <vix/engine/NativeProject.hpp>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
namespace vix::engine::native
{
  // One-based TOML parser coordinates. No implicit conversion to byte or
  // display-cell offsets; source may identify a virtual document.
  struct ManifestLocation
  {
    std::string source;
    std::optional<std::size_t> line;
    std::optional<std::size_t> column;
  };
  enum class ParseErrorCode
  {
    toml_syntax_error,
    unsupported_format,
    missing_field,
    unknown_field,
    wrong_type,
    invalid_value,
    invalid_discriminated_shape,
    io_error
  };

  struct ParseIssue
  {
    ParseErrorCode code{ParseErrorCode::invalid_value};
    std::string fieldPath;
    std::string message;
    std::optional<ManifestLocation> location;
  };

  template <typename T>
  struct ParseResult
  {
    std::optional<T> value;
    std::vector<ParseIssue> issues;
    [[nodiscard]] bool valid() const noexcept { return value.has_value() && issues.empty(); }
  };

  // Parsing establishes syntax and document shape. Semantic validation and
  // provider-specific dependency resolution remain explicit operations.
  [[nodiscard]] ParseResult<NativeProject> parse_native_manifest_text(
      std::string_view text, std::string_view source = "<text>");
  [[nodiscard]] ParseResult<NativeProject> parse_native_manifest_file(const std::filesystem::path &path);

  [[nodiscard]] std::string_view to_string(ParseErrorCode code) noexcept;
}
#endif
