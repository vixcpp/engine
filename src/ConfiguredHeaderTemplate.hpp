#ifndef VIX_ENGINE_CONFIGURED_HEADER_TEMPLATE_HPP
#define VIX_ENGINE_CONFIGURED_HEADER_TEMPLATE_HPP
#include <vix/engine/NativeProject.hpp>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
namespace vix::engine::native::detail
{
  inline constexpr std::size_t configuredTemplateLimit = 1024 * 1024;
  inline constexpr std::size_t configuredOutputLimit = 8 * 1024 * 1024;
  // Pure, bounded byte substitution. No expressions, environment, source
  // lookup, escaping policy, recursive expansion, or user code execution.
  [[nodiscard]] std::optional<std::string> configured_header_issue(const NativeConfiguredHeader &header);
  [[nodiscard]] std::optional<std::string> configured_source_issue(const NativeConfiguredSource &source);
  [[nodiscard]] std::optional<std::string> render_configured_header(
      std::string_view source, const std::vector<std::pair<std::string, std::string>> &values,
      std::string &diagnostic);
}
#endif
