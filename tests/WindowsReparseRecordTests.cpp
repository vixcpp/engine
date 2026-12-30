#include "../src/WindowsReparseRecord.hpp"
#include <array>
#include <iostream>
#include <stdexcept>
#include <vector>
namespace d = vix::engine::detail;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
  void integer(std::vector<std::byte> &bytes, std::size_t offset, std::uint32_t value, unsigned width)
  { for (unsigned index = 0; index < width; ++index) bytes.at(offset + index) = static_cast<std::byte>((value >> (index * 8)) & 255u); }
  std::vector<std::byte> fixture(bool symlink, bool relative = false, bool reverse = false)
  {
    const std::u16string substitute = relative ? u"..\\SDK \u00e9" : u"\\??\\C:\\SDK \u00e9";
    const std::u16string print = u"display \u03bb";
    const std::size_t prefix = symlink ? 20u : 16u;
    const auto first = reverse ? print : substitute, second = reverse ? substitute : print;
    std::vector<std::byte> bytes(prefix + (first.size() + second.size() + 2) * 2);
    integer(bytes, 0, symlink ? 0xa000000cu : 0xa0000003u, 4);
    integer(bytes, 4, static_cast<std::uint32_t>(bytes.size() - 8), 2);
    const auto offset = static_cast<std::uint32_t>((first.size() + 1) * 2);
    integer(bytes, 8, reverse ? offset : 0, 2); integer(bytes, 10, static_cast<std::uint32_t>(substitute.size() * 2), 2);
    integer(bytes, 12, reverse ? 0 : offset, 2); integer(bytes, 14, static_cast<std::uint32_t>(print.size() * 2), 2);
    if (symlink) integer(bytes, 16, relative ? 1u : 0u, 4);
    std::size_t cursor = prefix;
    for (const auto *value : {&first, &second})
    {
      for (const auto unit : *value) { integer(bytes, cursor, unit, 2); cursor += 2; }
      cursor += 2;
    }
    return bytes;
  }
}
int main()
{
  try
  {
    for (const bool symlink : {false, true})
      for (const bool relative : {false, true})
      {
        if (relative && !symlink) continue;
        auto original = fixture(symlink, relative);
        const auto parsed = d::decode_windows_reparse_record(original);
        require(parsed && parsed->relative == relative && parsed->substituteName ==
            (relative ? u"..\\SDK \u00e9" : u"\\??\\C:\\SDK \u00e9") && parsed->printName == u"display \u03bb", "reparse names, flags, ownership or UTF-16 units were lost");
        require(d::decode_windows_reparse_record(fixture(symlink, relative, true)) == parsed,
            "reparse string offsets were treated as a fixed name order");
        const auto material = d::windows_reparse_lookup_material(*parsed);
        auto changed = *parsed; changed.printName = u"another display";
        require(d::windows_reparse_lookup_material(changed) == material, "print-only reparse metadata changed filesystem lookup identity");
        changed = *parsed; changed.substituteName.back() = u'x';
        require(d::windows_reparse_lookup_material(changed) != material, "different junction/symlink target reused its lookup identity");
        changed = *parsed; changed.relative = !changed.relative;
        require(d::windows_reparse_lookup_material(changed) != material, "relative and absolute symlinks shared lookup identity");
        for (std::size_t size = 0; size < original.size(); ++size)
          require(!d::decode_windows_reparse_record(std::span{original}.first(size)), "truncated reparse data was accepted");
        for (const auto &[field, value, width] : std::vector<std::array<std::uint32_t, 3>>{
            {0, 0xa000001du, 4}, {4, 0, 2}, {4, 65535, 2}, {8, 1, 2}, {8, 65534, 2}, {10, 1, 2}, {10, 65534, 2},
            {12, 1, 2}, {12, 65534, 2}, {14, 1, 2}, {14, 65534, 2}})
        {
          auto bytes = original; integer(bytes, field, value, width);
          require(!d::decode_windows_reparse_record(bytes), "invalid reparse tag, length or name extent was accepted");
        }
        auto bytes = original; integer(bytes, 6, 65535, 2);
        require(d::decode_windows_reparse_record(bytes) == parsed, "reserved query information was treated as a lookup fact");
        bytes = original; integer(bytes, 14, 0, 2); integer(bytes, 12, 65535, 2);
        const auto absent = d::decode_windows_reparse_record(bytes);
        require(absent && absent->printName.empty() && absent->substituteName == parsed->substituteName,
            "an absent print name acquired a fictitious addressed string");
        bytes = original; integer(bytes, 10, 0, 2);
        require(!d::decode_windows_reparse_record(bytes), "empty substitute name was accepted as a path binding");
        bytes = original; integer(bytes, symlink ? 20u : 16u, 0, 2);
        require(!d::decode_windows_reparse_record(bytes), "embedded NUL truncated a reported reparse target");
        if (symlink)
        {
          bytes = original; integer(bytes, 16, 2, 4);
          require(!d::decode_windows_reparse_record(bytes), "unknown symlink flags were assigned relative/absolute semantics");
        }
        original.assign(original.size(), std::byte{});
        require(!parsed->substituteName.empty(), "returned reparse names borrowed destroyed record data");
      }
    require(!d::decode_windows_reparse_record(std::vector<std::byte>(16385)), "reparse data exceeded its resource limit");
    std::cout << checks << " bounded Windows reparse record checks passed; no Windows filesystem was queried\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
