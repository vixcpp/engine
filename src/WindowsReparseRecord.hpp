#ifndef VIX_ENGINE_WINDOWS_REPARSE_RECORD_HPP
#define VIX_ENGINE_WINDOWS_REPARSE_RECORD_HPP
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace vix::engine::detail
{
  struct WindowsReparseRecord
  {
    std::uint32_t tag{0};
    bool relative{false};
    // Reported UTF-16 code units, not authorization to open a host path.
    std::u16string substituteName, printName;
    bool operator==(const WindowsReparseRecord &) const = default;
  };
  // Microsoft symlink/mount-point payloads only, at most 16 KiB. Reserved
  // fields and inter-string padding are not lookup facts. Offsets and lengths
  // are bytes relative to PathBuffer, independently of host wchar_t/endianness.
  inline std::optional<WindowsReparseRecord> decode_windows_reparse_record(std::span<const std::byte> bytes)
  {
    if (bytes.size() < 16 || bytes.size() > 16384) return std::nullopt;
    const auto integer = [&](std::size_t offset, unsigned width) {
      std::uint32_t value = 0;
      for (unsigned index = 0; index < width; ++index)
        value |= std::to_integer<std::uint32_t>(bytes[offset + index]) << (index * 8);
      return value;
    };
    WindowsReparseRecord record;
    record.tag = integer(0, 4);
    const bool symlink = record.tag == 0xa000000cu;
    if (!symlink && record.tag != 0xa0000003u) return std::nullopt;
    const std::size_t prefix = symlink ? 20u : 16u;
    if (bytes.size() < prefix || integer(4, 2) != bytes.size() - 8) return std::nullopt;
    if (symlink)
    {
      const auto flags = integer(16, 4);
      if (flags > 1) return std::nullopt;
      record.relative = flags == 1;
    }
    const auto name = [&](std::size_t field) -> std::optional<std::u16string> {
      const auto offset = integer(field, 2), length = integer(field + 2, 2);
      if (!length) return std::u16string{}; // No bytes are addressed by an absent print name.
      if ((offset & 1u) || (length & 1u) || offset > bytes.size() - prefix || length > bytes.size() - prefix - offset) return std::nullopt;
      std::u16string value;
      value.reserve(length / 2);
      for (std::size_t index = 0; index < length; index += 2)
      {
        const auto unit = integer(prefix + offset + index, 2);
        if (!unit) return std::nullopt; // Embedded NUL cannot be a path component.
        value.push_back(static_cast<char16_t>(unit));
      }
      return value;
    };
    auto substitute = name(8), print = name(12);
    if (!substitute || substitute->empty() || !print) return std::nullopt;
    record.substituteName = std::move(*substitute); record.printName = std::move(*print);
    return record;
  }
  // Lookup identity excludes print-only names, offsets, reserved fields and
  // padding. Keep original UTF-16 units and relative/absolute semantics.
  inline std::string windows_reparse_lookup_material(const WindowsReparseRecord &record)
  {
    std::string result = "native-windows-reparse-lookup-v1:" + std::to_string(record.tag) + ':' +
        std::to_string(record.relative) + ':' + std::to_string(record.substituteName.size()) + ':';
    for (const auto unit : record.substituteName)
    { result.push_back(static_cast<char>(unit & 255u)); result.push_back(static_cast<char>(unit >> 8u)); }
    return result;
  }
}
#endif
