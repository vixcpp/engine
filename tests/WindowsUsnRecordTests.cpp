#include "../src/WindowsUsnRecord.hpp"
#include <iostream>
#include <stdexcept>
#include <vector>

namespace d = vix::engine::detail;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
  void integer(std::vector<std::byte> &bytes, std::size_t offset, std::uint64_t value, unsigned count)
  { for (unsigned index = 0; index < count; ++index) bytes.at(offset + index) = static_cast<std::byte>((value >> (index * 8u)) & 255u); }
  std::vector<std::byte> record(unsigned major)
  {
    const auto prefix = major == 2 ? 60u : 76u, idBytes = major == 2 ? 8u : 16u;
    std::vector<std::byte> bytes(prefix + 4, std::byte{});
    integer(bytes, 0, bytes.size(), 4); integer(bytes, 4, major, 2);
    for (unsigned index = 0; index < idBytes; ++index)
    { bytes[8 + index] = static_cast<std::byte>(index + 1); bytes[8 + idBytes + index] = static_cast<std::byte>(index + 17); }
    integer(bytes, 8 + 2 * idBytes, 0x1234567890abcdefuLL, 8);
    integer(bytes, prefix - 4, 4, 2); integer(bytes, prefix - 2, prefix, 2);
    // Bounded UTF-16 filename bytes are not interpreted as host paths.
    integer(bytes, prefix, 0x00e9, 2); integer(bytes, prefix + 2, 'x', 2);
    return bytes;
  }
}
int main()
{
  try
  {
    for (const auto major : {2u, 3u})
    {
      const auto original = record(major); const auto parsed = d::decode_windows_usn_file_record(original);
      const auto prefix = major == 2 ? 60u : 76u, idBytes = major == 2 ? 8u : 16u;
      require(parsed && parsed->majorVersion == major && parsed->usn == 0x1234567890abcdefuLL, "USN width, byte order or version was lost");
      for (unsigned index = 0; index < 16; ++index)
        require(parsed->fileId[index] == (index < idBytes ? index + 1 : 0) && parsed->parentId[index] == (index < idBytes ? index + 17 : 0),
            "USN file/parent identifiers were truncated or invented");
      for (const auto offset : {8 + 2 * idBytes + 8, 8 + 2 * idBytes + 16, 8 + 2 * idBytes + 20})
      {
        auto bytes = original; integer(bytes, offset, 0xffffffffu, 4);
        require(d::decode_windows_usn_file_record(bytes) == parsed, "unavailable USN timestamp, reason or source information affected file evidence");
      }
      for (std::size_t length = 0; length < original.size(); ++length)
        require(!d::decode_windows_usn_file_record(std::span{original}.first(length)), "truncated USN file record was accepted");
      for (const auto &[offset, value, width] : std::vector<std::array<unsigned, 3>>{
          {0, prefix - 1, 4}, {0, prefix + 5, 4}, {4, 1, 2}, {4, 4, 2}, {6, 1, 2},
          {prefix - 4, 3, 2}, {prefix - 4, 6, 2}, {prefix - 2, prefix - 2, 2}, {prefix - 2, prefix + 1, 2}, {prefix - 2, prefix + 6, 2}})
      {
        auto bytes = original; integer(bytes, offset, value, width);
        require(!d::decode_windows_usn_file_record(bytes), "invalid USN record length, filename range or version was accepted");
      }
      auto negative = original; integer(negative, 8 + 2 * idBytes, 0xffffffffffffffffuLL, 8);
      require(!d::decode_windows_usn_file_record(negative), "negative USN was interpreted as a monotonic observation");
      auto zero = original; integer(zero, 8 + 2 * idBytes, 0, 8);
      require(d::decode_windows_usn_file_record(zero)->usn == 0, "a missing initial journal sequence was invented");
    }
    require(!d::decode_windows_usn_file_record(std::vector<std::byte>(4097)), "USN file-record resource limit was ignored");
    std::cout << checks << " bounded Windows USN record checks passed; no Windows filesystem was queried\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
