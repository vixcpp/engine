#ifndef VIX_ENGINE_WINDOWS_ENVIRONMENT_HPP
#define VIX_ENGINE_WINDOWS_ENVIRONMENT_HPP
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vix::engine::detail
{
  // A bounded UTF-8 process boundary. Never fall back to a locale code page.
  inline std::optional<std::wstring> windows_environment_text(std::string_view text)
  {
    if (text.size() > 1024 * 1024 || text.find('\0') != std::string_view::npos) return std::nullopt;
    if (text.empty()) return std::wstring{};
    const auto bytes = static_cast<int>(text.size());
    const int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, nullptr, 0);
    if (units <= 0) return std::nullopt;
    std::wstring result(static_cast<std::size_t>(units), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, result.data(), units) != units)
      return std::nullopt;
    return result;
  }

  inline bool windows_environment_name_equal(std::string_view left, std::string_view right)
  {
    const auto a = windows_environment_text(left), b = windows_environment_text(right);
    if (!a || !b || a->empty() || b->empty()) return false;
    return CompareStringOrdinal(a->data(), static_cast<int>(a->size()),
                                b->data(), static_cast<int>(b->size()), TRUE) == CSTR_EQUAL;
  }

  struct WindowsEnvironmentBlock
  {
    std::wstring text;
    std::string issue;
  };

  struct WindowsEnvironmentNameLess
  {
    bool operator()(const std::wstring &a, const std::wstring &b) const
    {
      // Callers validate nonempty, bounded keys before insertion.
      return CompareStringOrdinal(a.data(), static_cast<int>(a.size()),
                                  b.data(), static_cast<int>(b.size()), TRUE) == CSTR_LESS_THAN;
    }
  };

  // Inheritance without overrides is represented by an empty text (nullptr at
  // CreateProcessW). Every explicit block, including an empty one, ends in two
  // NULs. Windows names compare in ordinal Unicode order, independent of locale.
  inline WindowsEnvironmentBlock make_windows_environment_block(
      const std::vector<std::pair<std::string, std::string>> &overrides, bool inherit)
  {
    if (inherit && overrides.empty()) return {};
    constexpr std::size_t budget = 1024 * 1024; // UTF-16 units, including separators.
    std::map<std::wstring, std::wstring, WindowsEnvironmentNameLess> entries;
    std::size_t total = 1;
    const auto insert = [&](std::wstring name, std::wstring value) {
      const auto previous = entries.find(name);
      if (previous != entries.end()) total -= previous->first.size() + previous->second.size() + 2;
      const auto units = (previous == entries.end() ? name.size() : previous->first.size()) + value.size() + 2;
      if (units > budget - total) return false;
      total += units;
      entries.insert_or_assign(std::move(name), std::move(value));
      return true;
    };
    if (inherit)
    {
      struct OwnedEnvironment
      {
        LPWCH value{GetEnvironmentStringsW()};
        ~OwnedEnvironment() { if (value) FreeEnvironmentStringsW(value); }
      } environment;
      if (!environment.value) return {{}, "cannot acquire inherited Windows environment"};
      for (const wchar_t *entry = environment.value; *entry;)
      {
        std::size_t size = 0;
        while (size < budget && entry[size] != L'\0') ++size;
        if (size == budget) return {{}, "Windows environment exceeds 1 Mi UTF-16 units"};
        const std::wstring_view text{entry, size};
        // Preserve Windows' inherited per-drive current-directory variables.
        const auto separator = text.find(L'=', text.front() == L'=' ? 1 : 0);
        if (separator == std::wstring_view::npos || separator == 0)
          return {{}, "inherited Windows environment entry is malformed"};
        if (!insert(std::wstring{text.substr(0, separator)}, std::wstring{text.substr(separator + 1)}))
          return {{}, "Windows environment exceeds 1 Mi UTF-16 units"};
        entry += size + 1;
      }
    }
    for (const auto &[name, value] : overrides)
    {
      if (name.empty() || name.size() > 32767 || name.find('=') != std::string::npos)
        return {{}, "Windows environment contains an invalid variable name"};
      auto key = windows_environment_text(name), content = windows_environment_text(value);
      if (!key || !content) return {{}, "Windows environment requires UTF-8 without embedded NULs"};
      if (!insert(std::move(*key), std::move(*content)))
        return {{}, "Windows environment exceeds 1 Mi UTF-16 units"};
    }
    std::wstring block;
    block.reserve(total + 1);
    for (const auto &[name, value] : entries)
    {
      block += name; block.push_back(L'='); block += value; block.push_back(L'\0');
    }
    block.push_back(L'\0');
    if (entries.empty()) block.push_back(L'\0');
    return {std::move(block), {}};
  }
}
#endif
#endif
