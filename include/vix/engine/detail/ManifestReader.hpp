#ifndef VIX_ENGINE_DETAIL_MANIFEST_READER_HPP
#define VIX_ENGINE_DETAIL_MANIFEST_READER_HPP
// Shared implementation for native project and frontend package metadata
// readers. This header is internal, not a stable public TOML interface.
#include <vix/engine/NativeManifest.hpp>
#include "tomlplusplus/toml.hpp"
#include <charconv>
#include <array>
#include <exception>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <type_traits>
#include <utility>
namespace vix::engine::native::detail
{
  using Table = toml::table;
  using Node = toml::node;
    inline GitRevisionRequirement parse_revision(std::string_view mode, std::string value)
    {
      if (mode == "commit")
        return CommitRevision{std::move(value)};
      if (mode == "tag")
        return TagRevision{std::move(value)};
      return BranchRevision{std::move(value)};
    }

    struct Failure
    {
      ParseIssue issue;
    };

    inline ParseIssue issue(ParseErrorCode code, std::string path, std::string message,
                     const toml::source_region *source = nullptr)
    {
      ParseIssue result{code, std::move(path), std::move(message), std::nullopt};
      if (source)
      {
        ManifestLocation location;
        if (source->path)
          location.source = *source->path;
        if (source->begin)
        {
          location.line = source->begin.line;
          location.column = source->begin.column;
        }
        if (!location.source.empty() || location.line || location.column)
          result.location = std::move(location);
      }
      return result;
    }

    [[noreturn]] inline void fail(ParseErrorCode code, std::string_view path,
                           const std::string &message, const Node *node = nullptr)
    {
      throw Failure{issue(code, std::string{path}, message, node ? &node->source() : nullptr)};
    }

    // The returned node is owned by `table`; the non-owning path is used only
    // synchronously to construct an owned diagnostic if the key is absent.
    inline const Node &required(const Table &table, std::string_view key, std::string_view path)
    {
      if (const auto *node = table.get(key))
        return *node;
      fail(ParseErrorCode::missing_field,
           path.empty() ? std::string{key} : std::string{path} + "." + std::string(key),
           "required field is missing");
    }

    inline void strict_keys(const Table &table, std::initializer_list<std::string_view> allowed,
                     const std::string &path)
    {
      for (const auto &entry : table)
      {
        const std::string key{entry.first.str()};
        bool known = false;
        for (const auto candidate : allowed)
          if (key == candidate)
          {
            known = true;
            break;
          }
        if (!known)
          throw Failure{issue(ParseErrorCode::unknown_field,
                              path.empty() ? key : path + "." + key, "unknown field", &entry.first.source())};
      }
    }

    // The returned table is owned by `node`; path is never retained.
    inline const Table &as_table(const Node &node, std::string_view path)
    {
      if (const auto *table = node.as_table())
        return *table;
      fail(ParseErrorCode::wrong_type, path, "expected a table", &node);
    }

    inline std::string string_value(const Node &node, std::string_view path)
    {
      if (!node.is_string())
        fail(ParseErrorCode::wrong_type, path, "expected a string", &node);
      if (const auto value = node.value<std::string>())
        return *value;
      fail(ParseErrorCode::wrong_type, path, "expected a string", &node);
    }

    inline std::string required_string(const Table &table, std::string_view key, const std::string &path)
    {
      const auto &node = required(table, key, path);
      return string_value(node, path + "." + std::string(key));
    }

    inline std::optional<std::string> optional_string(const Table &table, std::string_view key,
                                               const std::string &path)
    {
      const auto *node = table.get(key);
      if (!node)
        return std::nullopt;
      return string_value(*node, path + "." + std::string(key));
    }

    inline const toml::array &as_array(const Node &node, std::string_view path)
    {
      if (const auto *array = node.as_array())
        return *array;
      fail(ParseErrorCode::wrong_type, path, "expected an array", &node);
    }

    inline std::vector<std::string> string_array(const Node &node, const std::string &path)
    {
      const auto &array = as_array(node, path);
      std::vector<std::string> values;
      values.reserve(array.size());
      std::size_t index = 0;
      for (const auto &element : array)
        values.push_back(string_value(element, path + "[" + std::to_string(index++) + "]"));
      return values;
    }

    template <typename T, typename F>
    inline std::vector<T> table_array(const Table &parent, std::string_view key,
                               const std::string &path, bool requiredField, F parse)
    {
      const auto collectionPath = path.empty() ? std::string{key} : path + "." + std::string(key);
      const auto *node = parent.get(key);
      if (!node)
      {
        if (requiredField)
          fail(ParseErrorCode::missing_field, collectionPath, "required array is missing");
        return {};
      }
      const auto &array = as_array(*node, collectionPath);
      // TOML has no array-of-tables spelling for an empty collection. Permit
      // `[]` only when empty; nonempty collections must be table arrays.
      if (!array.is_array_of_tables() && !array.empty())
        fail(ParseErrorCode::wrong_type, collectionPath, "expected an array of tables", node);
      std::vector<T> values;
      values.reserve(array.size());
      std::size_t index = 0;
      for (const auto &element : array)
      {
        const auto itemPath = collectionPath + "[" + std::to_string(index++) + "]";
        values.push_back(parse(as_table(element, itemPath), itemPath));
      }
      return values;
    }

    inline std::int64_t format_value(const Table &root, std::int64_t maximum = 1)
    {
      const auto &node = required(root, "format", "");
      if (!node.is_integer())
        fail(ParseErrorCode::wrong_type, "format", "format must be an integer", &node);
      const auto integer = node.value<std::int64_t>();
      if (!integer)
        fail(ParseErrorCode::wrong_type, "format", "format must be an integer", &node);
      if (*integer < 1 || *integer > maximum)
        fail(ParseErrorCode::unsupported_format, "format", "unsupported format version", &node);
      return *integer;
    }

    inline CxxStandard standard_value(const std::string &value, const std::string &path, const Node *node = nullptr)
    {
      if (value == "c++20")
        return CxxStandard::cxx20;
      if (value == "c++23")
        return CxxStandard::cxx23;
      fail(ParseErrorCode::invalid_value, path, "expected c++20 or c++23", node);
    }

    inline CStandard c_standard_value(const std::string &value, const std::string &path, const Node *node)
    {
      if (value == "c99") return CStandard::c99;
      if (value == "c11") return CStandard::c11;
      if (value == "c17") return CStandard::c17;
      fail(ParseErrorCode::invalid_value, path, "expected c99, c11, or c17", node);
    }

    inline UsageVisibility visibility_value(const std::string &value, const std::string &path, const Node *node = nullptr)
    {
      if (value == "private")
        return UsageVisibility::private_;
      if (value == "public")
        return UsageVisibility::public_;
      if (value == "interface")
        return UsageVisibility::interface_;
      fail(ParseErrorCode::invalid_value, path, "expected private, public, or interface", node);
    }

    inline std::uint64_t numeric_component(std::string_view text, const std::string &path, const Node &node)
    {
      if (text.empty() || (text.size() > 1 && text.front() == '0'))
        fail(ParseErrorCode::invalid_value, path, "invalid semantic-version numeric component", &node);
      std::uint64_t value{};
      const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
      if (result.ec != std::errc{} || result.ptr != text.data() + text.size())
        fail(ParseErrorCode::invalid_value, path, "invalid semantic-version numeric component", &node);
      return value;
    }

    inline Version version_value(const Node &node, const std::string &path)
    {
      const auto text = string_value(node, path);
      if (text.find('+') != std::string::npos)
        fail(ParseErrorCode::invalid_value, path, "build metadata is not supported", &node);
      const auto dash = text.find('-');
      const auto core = std::string_view{text}.substr(0, dash);
      const auto first = core.find('.');
      const auto second = first == std::string_view::npos ? first : core.find('.', first + 1);
      if (first == std::string_view::npos || second == std::string_view::npos || core.find('.', second + 1) != std::string_view::npos)
        fail(ParseErrorCode::invalid_value, path, "version must be major.minor.patch with optional prerelease", &node);
      Version version;
      version.major = numeric_component(core.substr(0, first), path, node);
      version.minor = numeric_component(core.substr(first + 1, second - first - 1), path, node);
      version.patch = numeric_component(core.substr(second + 1), path, node);
      if (dash != std::string::npos)
      {
        const auto prerelease = std::string_view{text}.substr(dash + 1);
        if (prerelease.empty())
          fail(ParseErrorCode::invalid_value, path, "prerelease must be nonempty", &node);
        version.prerelease = std::string{prerelease};
      }
      return version;
    }

    inline std::string mode_key(const Table &table, std::initializer_list<std::string_view> modes,
                         const std::string &path, const Node &node)
    {
      std::string found;
      std::size_t count = 0;
      for (const auto mode : modes)
        if (table.contains(mode))
        {
          found = mode;
          ++count;
        }
      if (count != 1)
        fail(ParseErrorCode::invalid_discriminated_shape, path,
             "exactly one discriminator must be present", &node);
      return found;
    }

    inline PackageRequirement package_requirement(const Table &table, const std::string &path)
    {
      const auto alias = required_string(table, "alias", path);
      const auto sourceNode = &required(table, "source", path);
      const auto source = string_value(*sourceNode, path + ".source");
      if (source == "registry")
      {
        strict_keys(table, {"alias", "source", "registry", "publisher", "name", "requirement"}, path);
        RegistryPackageIdentity identity{
            required_string(table, "registry", path),
            required_string(table, "publisher", path),
            required_string(table, "name", path)};
        const auto &requirementNode = required(table, "requirement", path);
        const auto &requirement = as_table(requirementNode, path + ".requirement");
        strict_keys(requirement, {"exact", "compatible"}, path + ".requirement");
        const auto mode = mode_key(requirement, {"exact", "compatible"}, path + ".requirement", requirementNode);
        const auto version = version_value(required(requirement, mode, path + ".requirement"), path + ".requirement." + mode);
        if (mode == "exact")
          return {alias, RegistryRequirement{std::move(identity), ExactVersion{version}}};
        return {alias, RegistryRequirement{std::move(identity), CompatibleVersion{version}}};
      }
      if (source == "git")
      {
        strict_keys(table, {"alias", "source", "repository", "revision"}, path);
        // Preserve the declared locator byte-for-byte here. Host-aware Git
        // normalization belongs to the later resolution/canonicalization layer.
        auto repository = required_string(table, "repository", path);
        const auto &revisionNode = required(table, "revision", path);
        const auto &revision = as_table(revisionNode, path + ".revision");
        strict_keys(revision, {"commit", "tag", "branch"}, path + ".revision");
        const auto mode = mode_key(revision, {"commit", "tag", "branch"}, path + ".revision", revisionNode);
        auto value = string_value(required(revision, mode, path + ".revision"), path + ".revision." + mode);
        auto parsed = parse_revision(mode, std::move(value));
        return {alias, GitRequirement{std::move(repository), true, std::move(parsed)}};
      }
      fail(ParseErrorCode::invalid_value, path + ".source", "source must be registry or git", sourceNode);
    }

    inline std::vector<PackageRequirement> requirements(const Table &root, const std::string &path)
    {
      return table_array<PackageRequirement>(root, "packages", path, false,
                                             [](const Table &table, const std::string &itemPath)
                                             { return package_requirement(table, itemPath); });
    }

    template <typename T, typename Convert>
    inline ParseResult<T> parse_text(std::string_view text, std::string_view source, Convert convert)
    {
      try
      {
        auto document = toml::parse(text, source);
        return ParseResult<T>{convert(document), {}};
      }
      catch (const Failure &failure)
      {
        return ParseResult<T>{std::nullopt, {failure.issue}};
      }
      catch (const toml::parse_error &error)
      {
        return ParseResult<T>{std::nullopt, {issue(ParseErrorCode::toml_syntax_error, "", std::string{error.description()}, &error.source())}};
      }
      catch (const std::exception &error)
      {
        return ParseResult<T>{std::nullopt, {issue(ParseErrorCode::toml_syntax_error, "", error.what())}};
      }
    }

    template <typename T, typename Parse>
    inline ParseResult<T> parse_file(const std::filesystem::path &path, Parse parse)
    {
      std::error_code error;
      if (!std::filesystem::is_regular_file(path, error) || error)
        return {std::nullopt, {issue(ParseErrorCode::io_error, "", "unable to open input file: " + path.string())}};
      std::ifstream input(path, std::ios::binary);
      if (!input)
        return {std::nullopt, {issue(ParseErrorCode::io_error, "", "unable to open input file: " + path.string())}};
      std::string text;
      std::array<char, 8192> buffer{};
      while (input)
      {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count > 0) text.append(buffer.data(), static_cast<std::size_t>(count));
      }
      if (input.bad() || !input.eof())
        return {std::nullopt, {issue(ParseErrorCode::io_error, "", "unable to read input file: " + path.string())}};
      return parse(text, path.string());
    }
}
#endif
