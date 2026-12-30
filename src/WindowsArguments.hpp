#ifndef VIX_ENGINE_WINDOWS_ARGUMENTS_HPP
#define VIX_ENGINE_WINDOWS_ARGUMENTS_HPP
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vix::engine::detail
{
  // Quote one already decoded argument using the CRT argument convention.
  // The native process boundary validates encoding and the whole command's
  // UTF-16 limit. Keeping this formatter shared makes its syntax testable on
  // other hosts without pretending to execute a Windows process.
  template<class Character>
  inline std::optional<std::basic_string<Character>> quote_windows_argument(std::basic_string_view<Character> argument, bool alwaysQuote = false)
  {
    if (argument.size() > 32766) return std::nullopt;
    const auto quote = static_cast<Character>('"'), slash = static_cast<Character>('\\');
    bool quoted = alwaysQuote || argument.empty();
    for (const auto byte : argument)
      quoted = quoted || byte == static_cast<Character>(' ') || byte == static_cast<Character>('\t') ||
          byte == quote || byte == static_cast<Character>('\n') || byte == static_cast<Character>('\r');
    if (!quoted) return std::basic_string<Character>{argument};
    std::basic_string<Character> result(1, quote);
    std::size_t slashes = 0;
    for (const auto byte : argument)
    {
      if (byte == slash) { ++slashes; continue; }
      if (byte == quote) result.append(slashes * 2 + 1, slash);
      else result.append(slashes, slash);
      slashes = 0; result.push_back(byte);
    }
    result.append(slashes * 2, slash); result.push_back(quote);
    return result;
  }

  // Argument text, not argv[0] and not a shell program. Backslashes only escape
  // quotes; apostrophes, percent signs, carets and metacharacters are literal.
  // Unlike the permissive CRT fallback, incomplete quoting is rejected.
  inline std::optional<std::vector<std::string>> parse_windows_arguments(std::string_view text,
      std::size_t maxUnits = 32767, std::size_t maxArguments = 8192)
  {
    if (!maxUnits || maxUnits > 32767 || !maxArguments || maxArguments > 16384 || text.size() > maxUnits * 4) return std::nullopt;
    // Validate the UTF-8 process boundary and count native UTF-16 units, so a
    // byte-based limit does not arbitrarily reject non-ASCII tool arguments.
    std::size_t units = 0;
    for (std::size_t index = 0; index < text.size();)
    {
      const auto lead = static_cast<unsigned char>(text[index++]);
      std::uint32_t scalar = 0, minimum = 0; unsigned tails = 0;
      if (lead < 0x80) { if ((lead < 32 && lead != '\t') || lead == 127) return std::nullopt; scalar = lead; }
      else if (lead >= 0xc2 && lead <= 0xdf) { scalar = lead & 31u; tails = 1; minimum = 0x80; }
      else if (lead >= 0xe0 && lead <= 0xef) { scalar = lead & 15u; tails = 2; minimum = 0x800; }
      else if (lead >= 0xf0 && lead <= 0xf4) { scalar = lead & 7u; tails = 3; minimum = 0x10000; }
      else return std::nullopt;
      if (tails > text.size() - index) return std::nullopt;
      for (unsigned tail = 0; tail < tails; ++tail)
      {
        const auto byte = static_cast<unsigned char>(text[index++]);
        if ((byte & 0xc0u) != 0x80u) return std::nullopt;
        scalar = (scalar << 6u) | (byte & 63u);
      }
      if (scalar < minimum || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) return std::nullopt;
      units += scalar > 0xffff ? 2u : 1u;
      if (units > maxUnits) return std::nullopt;
    }
    std::vector<std::string> result;
    std::string current; bool quoted = false, started = false;
    for (std::size_t index = 0; index < text.size();)
    {
      const auto byte = text[index];
      if (!quoted && (byte == ' ' || byte == '\t'))
      {
        if (started)
        { if (result.size() >= maxArguments) return std::nullopt; result.push_back(std::move(current)); current.clear(); started = false; }
        ++index; continue;
      }
      started = true;
      if (byte == '\\')
      {
        const auto begin = index;
        while (index < text.size() && text[index] == '\\') ++index;
        const auto count = index - begin;
        if (index == text.size() || text[index] != '"') { current.append(count, '\\'); continue; }
        current.append(count / 2, '\\');
        if (count % 2) { current.push_back('"'); ++index; continue; }
        // An even slash count leaves an ordinary quote below.
      }
      if (text[index] == '"')
      {
        if (quoted && index + 1 < text.size() && text[index + 1] == '"') { current.push_back('"'); index += 2; }
        else { quoted = !quoted; ++index; }
      }
      else current.push_back(text[index++]);
    }
    if (quoted) return std::nullopt;
    if (started)
    { if (result.size() >= maxArguments) return std::nullopt; result.push_back(std::move(current)); }
    return result;
  }
}
#endif
