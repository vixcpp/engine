#ifndef VIX_ENGINE_CONTENT_HASH_STREAM_HPP
#define VIX_ENGINE_CONTENT_HASH_STREAM_HPP
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
namespace vix::engine::detail
{
  // The caller supplies an already opened, authorized stream. This shares the
  // existing implementation and byte limit with file hashing; no new digest
  // format or cache is introduced.
  [[nodiscard]] std::optional<std::string> sha256_stream_bounded(std::istream &input, std::uintmax_t maxBytes);
}
#endif
