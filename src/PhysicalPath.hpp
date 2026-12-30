#ifndef VIX_ENGINE_PHYSICAL_PATH_HPP
#define VIX_ENGINE_PHYSICAL_PATH_HPP
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include "WindowsEnvironment.hpp"

namespace vix::engine::detail
{
  // Preserve the locator's parent and symlink semantics. Physical ancestor
  // comparison also recognizes Windows drive/path case aliases. Zero retains
  // the workspace's unbounded-by-policy filesystem ancestry contract.
  inline std::optional<std::filesystem::path> physical_relative_locator(
      const std::filesystem::path &path, const std::filesystem::path &root,
      std::size_t maximumAncestors = 0)
  {
    std::filesystem::path suffix;
    std::size_t depth = 0;
    for (auto ancestor = path; !ancestor.empty();)
    {
      if (maximumAncestors && ++depth > maximumAncestors) return std::nullopt;
      std::error_code error;
      if (std::filesystem::equivalent(ancestor, root, error) && !error)
        return suffix.empty() ? std::filesystem::path{"."} : suffix;
      const auto parent = ancestor.parent_path();
      if (parent == ancestor) break;
      suffix = suffix.empty() ? ancestor.filename() : ancestor.filename() / suffix;
      ancestor = parent;
    }
    return std::nullopt;
  }

  // Unlike physical containment, relocation removes only the declared root
  // locator (or its canonical spelling), never a descendant symlink or '..'.
  // This prevents an absolute symlink into the old tree from being certified
  // against an unrelated file in a relocated copy.
  inline std::optional<std::filesystem::path> source_relative_locator(
      const std::filesystem::path &path, const std::filesystem::path &declaredRoot,
      const std::filesystem::path &physicalRoot)
  {
    const auto same = [](const std::filesystem::path &left, const std::filesystem::path &right) {
#ifdef _WIN32
      const auto a = left.generic_wstring(), b = right.generic_wstring();
      return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
#else
      return left == right;
#endif
    };
    std::filesystem::path suffix;
    std::size_t depth = 0;
    for (auto ancestor = path; !ancestor.empty() && ++depth <= 256;)
    {
      std::error_code error;
      if ((same(ancestor, declaredRoot) || same(ancestor, physicalRoot)) &&
          std::filesystem::equivalent(ancestor, physicalRoot, error) && !error)
        return suffix.empty() ? std::filesystem::path{"."} : suffix;
      const auto parent = ancestor.parent_path();
      if (parent == ancestor) break;
      suffix = suffix.empty() ? ancestor.filename() : ancestor.filename() / suffix;
      ancestor = parent;
    }
    return std::nullopt;
  }

  inline bool source_root_reference(std::string_view value,
      const std::filesystem::path &declaredRoot, const std::filesystem::path &physicalRoot)
  {
#ifdef _WIN32
    const auto text = std::filesystem::path{std::u8string{value.begin(), value.end()}}.generic_wstring();
    for (const auto &root : {declaredRoot.generic_wstring(), physicalRoot.generic_wstring()})
      if (root.size() <= text.size())
        for (std::size_t offset = 0; offset <= text.size() - root.size(); ++offset)
          if (CompareStringOrdinal(text.data() + offset, static_cast<int>(root.size()), root.data(),
              static_cast<int>(root.size()), TRUE) == CSTR_EQUAL) return true;
    return false;
#else
    const auto bytes = [](const std::filesystem::path &path) {
      const auto text = path.generic_u8string(); return std::string{text.begin(), text.end()};
    };
    return value.find(bytes(declaredRoot)) != value.npos || value.find(bytes(physicalRoot)) != value.npos;
#endif
  }
}
#endif
