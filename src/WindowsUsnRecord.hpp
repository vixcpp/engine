#ifndef VIX_ENGINE_WINDOWS_USN_RECORD_HPP
#define VIX_ENGINE_WINDOWS_USN_RECORD_HPP
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace vix::engine::detail
{
  struct WindowsUsnFileRecord
  {
    std::uint16_t majorVersion{0};
    std::array<std::uint8_t, 16> fileId{}, parentId{};
    std::uint64_t usn{0};
    bool operator==(const WindowsUsnFileRecord &) const = default;
  };

  // FSCTL_READ_FILE_USN_DATA returns one V2/V3 record, unlike a journal read
  // with a leading continuation USN. Timestamp/reason/source fields of this
  // query are unavailable and must not be interpreted as reliable evidence.
  // A parsed USN is metadata, not a content hash or a lease against writers.
  // Repeated writes can coalesce while a handle remains open; callers must
  // separately establish their observation lifetime and content validity.
  inline std::optional<WindowsUsnFileRecord> decode_windows_usn_file_record(std::span<const std::byte> bytes) noexcept
  {
    if (bytes.size() < 8 || bytes.size() > 4096) return std::nullopt;
    const auto integer = [&](std::size_t offset, unsigned count) {
      std::uint64_t value = 0;
      for (unsigned index = 0; index < count; ++index)
        value |= static_cast<std::uint64_t>(std::to_integer<unsigned char>(bytes[offset + index])) << (index * 8u);
      return value;
    };
    const auto length = integer(0, 4), major = integer(4, 2), minor = integer(6, 2);
    if (length != bytes.size() || minor != 0 || (major != 2 && major != 3)) return std::nullopt;
    const auto prefix = major == 2 ? 60u : 76u;
    const auto idBytes = major == 2 ? 8u : 16u;
    if (length < prefix) return std::nullopt;
    const auto nameBytes = integer(prefix - 4, 2), nameOffset = integer(prefix - 2, 2);
    if ((nameBytes & 1u) || (nameOffset & 1u) || nameOffset < prefix || nameOffset > length || nameBytes > length - nameOffset)
      return std::nullopt;
    WindowsUsnFileRecord record;
    record.majorVersion = static_cast<std::uint16_t>(major);
    for (unsigned index = 0; index < idBytes; ++index)
    {
      record.fileId[index] = std::to_integer<std::uint8_t>(bytes[8 + index]);
      record.parentId[index] = std::to_integer<std::uint8_t>(bytes[8 + idBytes + index]);
    }
    record.usn = integer(8 + 2 * idBytes, 8);
    if (record.usn >> 63u) return std::nullopt;
    return record;
  }
}
#endif
