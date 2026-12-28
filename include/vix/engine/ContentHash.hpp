#ifndef VIX_ENGINE_CONTENT_HASH_HPP
#define VIX_ENGINE_CONTENT_HASH_HPP
#include <filesystem>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
namespace vix::engine
{
  // SHA-256 of exact input bytes, encoded as 64 lowercase hexadecimal digits.
  [[nodiscard]] std::string sha256_hex(std::string_view bytes);
  [[nodiscard]] std::optional<std::string> sha256_file(const std::filesystem::path &path);
  // Refuse a stream that exceeds maxBytes, even if it grows during reading.
  [[nodiscard]] std::optional<std::string> sha256_file_bounded(const std::filesystem::path &path, std::uintmax_t maxBytes);
}
#endif
