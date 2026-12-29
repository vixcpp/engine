/**
 *
 *  @file DependencyFile.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2026, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 *
 *  GCC/Clang dependency file parser
 *
 */

#include <vix/engine/DependencyFile.hpp>

#include "InputFingerprintMetrics.hpp"

#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>
#include <system_error>

namespace vix::engine
{
  namespace
  {
    static std::string read_text_file_or_empty(const fs::path &path)
    {
      std::ifstream in(path);
      if (!in)
        return {};

      std::ostringstream out;
      out << in.rdbuf();
      return out.str();
    }

    static bool is_space(char c)
    {
      return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    }

    static std::string join_continued_lines(const std::string &text)
    {
      std::string out;
      out.reserve(text.size());

      for (std::size_t i = 0; i < text.size(); ++i)
      {
        const char c = text[i];

        if (c == '\\')
        {
          if (i + 1 < text.size() && text[i + 1] == '\n')
          {
            out.push_back(' ');
            ++i;
            continue;
          }

          if (i + 2 < text.size() &&
              text[i + 1] == '\r' &&
              text[i + 2] == '\n')
          {
            out.push_back(' ');
            i += 2;
            continue;
          }
        }

        out.push_back(c);
      }

      return out;
    }

    static std::vector<std::string> tokenize_make_rule(const std::string &line)
    {
      std::vector<std::string> tokens;
      std::string current;

      bool escaped = false;

      for (char c : line)
      {
        if (escaped)
        {
          current.push_back(c);
          escaped = false;
          continue;
        }

        if (c == '\\')
        {
          escaped = true;
          continue;
        }

        if (is_space(c))
        {
          if (!current.empty())
          {
            tokens.push_back(current);
            current.clear();
          }
          continue;
        }

        current.push_back(c);
      }

      if (escaped)
        current.push_back('\\');

      if (!current.empty())
        tokens.push_back(current);

      return tokens;
    }

    static std::size_t find_unescaped_colon(const std::string &line)
    {
      bool escaped = false;
      std::size_t firstColon = std::string::npos;

      for (std::size_t i = 0; i < line.size(); ++i)
      {
        const char c = line[i];

        if (escaped)
        {
          escaped = false;
          continue;
        }

        if (c == '\\')
        {
          escaped = true;
          continue;
        }

        if (c == ':')
        {
          if (firstColon == std::string::npos)
            firstColon = i;
          // GCC and Clang do not quote path colons with -MQ, including
          // Windows drive letters. Their rule separator precedes whitespace
          // or the end of a phony rule; whitespace in a path is escaped.
          if (i + 1 == line.size() || is_space(line[i + 1]))
            return i;
        }
      }

      // Preserve compact rules such as "main.o:main.cpp".
      return firstColon;
    }

    static std::string trim_copy(const std::string &value)
    {
      std::size_t begin = 0;
      while (begin < value.size() && is_space(value[begin]))
        ++begin;

      std::size_t end = value.size();
      while (end > begin && is_space(value[end - 1]))
        --end;

      return value.substr(begin, end - begin);
    }

    static bool looks_like_phony_rule(
        const std::string &left,
        const std::string &right)
    {
      return !left.empty() && trim_copy(right).empty();
    }

    static fs::path unescape_make_path(const std::string &token)
    {
      std::string out;
      out.reserve(token.size());

      bool escaped = false;

      for (char c : token)
      {
        if (escaped)
        {
          out.push_back(c);
          escaped = false;
          continue;
        }

        if (c == '\\')
        {
          escaped = true;
          continue;
        }

        out.push_back(c);
      }

      if (escaped)
        out.push_back('\\');

      return fs::path{std::u8string{out.begin(), out.end()}};
    }
  } // namespace

  bool DependencyFile::valid() const
  {
    return !target.empty() && !dependencies.empty();
  }

  bool DependencyFile::has_dependency(const fs::path &dependency) const
  {
    const fs::path normalized = normalize_dependency_path(dependency);

    return std::find(
               dependencies.begin(),
               dependencies.end(),
               normalized) != dependencies.end();
  }

  void DependencyFile::add_dependency(const fs::path &dependency)
  {
    if (dependency.empty())
      return;

    const fs::path normalized = normalize_dependency_path(dependency);

    if (normalized.empty())
      return;

    if (has_dependency(normalized))
      return;

    dependencies.push_back(normalized);
  }

  fs::path normalize_dependency_path(const fs::path &path)
  {
    if (path.empty())
      return {};

    fs::path result = path.root_path();
    for (const auto &component : path.relative_path())
      if (!component.empty() && component != ".") result /= component;
    return result.empty() ? fs::path{"."} : result;
  }

  std::optional<DependencyFile> parse_dependency_file_text(
      const std::string &text,
      const fs::path &dependencyFilePath)
  {
    VIX_INPUT_COUNT(dependencyParses);
    VIX_INPUT_TIMER(dependencyParseNs);
    const std::string flattened = join_continued_lines(text);

    DependencyFile result;
    result.path = dependencyFilePath;
    std::set<fs::path> seenDependencies;

    std::istringstream in(flattened);
    std::string line;

    while (std::getline(in, line))
    {
      line = trim_copy(line);

      if (line.empty())
        continue;

      const std::size_t colon = find_unescaped_colon(line);
      if (colon == std::string::npos)
        continue;

      const std::string left = trim_copy(line.substr(0, colon));
      const std::string right = line.substr(colon + 1);

      if (left.empty())
        continue;

      if (looks_like_phony_rule(left, right))
        continue;

      if (result.target.empty())
      {
        const auto targets = tokenize_make_rule(left);
        if (!targets.empty())
          result.target = normalize_dependency_path(unescape_make_path(targets.front()));
      }

      const auto deps = tokenize_make_rule(right);
      for (const auto &dep : deps)
      {
        const fs::path depPath = unescape_make_path(dep);

        if (depPath.empty())
          continue;

        const fs::path normalized = normalize_dependency_path(depPath);
        if (!normalized.empty() && seenDependencies.insert(normalized).second)
          result.dependencies.push_back(normalized);
      }
    }

    if (!result.valid())
      return std::nullopt;

    return result;
  }

  std::optional<DependencyFile> read_dependency_file(const fs::path &path)
  {
    VIX_INPUT_COUNT(dependencyFileReads);
    if (path.empty())
      return std::nullopt;

    const std::string text = read_text_file_or_empty(path);
    if (text.empty())
      return std::nullopt;

    return parse_dependency_file_text(text, path);
  }

  bool dependency_file_matches(const fs::path &path, const fs::path &source,
                               const fs::path &object,
                               std::vector<fs::path> &dependencies)
  {
    const auto parsed = read_dependency_file(path);
    if (!parsed || !parsed->valid()) return false;

    const auto absolute = [](const fs::path &value, const fs::path &base,
                             fs::path &resolved)
    {
      const fs::path candidate = value.is_absolute() ? value : base / value;
      if (candidate.is_absolute())
      {
        resolved = normalize_dependency_path(candidate);
        return true;
      }
      std::error_code ec;
      resolved = normalize_dependency_path(fs::absolute(candidate, ec));
      return !ec;
    };
    fs::path expectedObject;
    fs::path expectedSource;
    fs::path reportedObject;
    if (!absolute(object, {}, expectedObject) ||
        !absolute(source, {}, expectedSource) ||
        !absolute(parsed->target, path.parent_path(), reportedObject))
      return false;
    if (reportedObject != expectedObject)
    {
      std::error_code leftError, rightError;
      const auto left = fs::weakly_canonical(reportedObject, leftError);
      const auto right = fs::weakly_canonical(expectedObject, rightError);
      if (leftError || rightError || left != right) return false;
    }

    bool foundSource = false;
    std::vector<fs::path> verified;
    verified.reserve(parsed->dependencies.size());
    bool firstDependency = true;
    for (const auto &dependency : parsed->dependencies)
    {
      fs::path resolved;
      if (!absolute(dependency, path.parent_path(), resolved)) return false;
      std::error_code sourceError;
      const bool reportedSourceAlias = firstDependency && resolved != expectedSource &&
          fs::equivalent(resolved, expectedSource, sourceError) && !sourceError;
      firstDependency = false;
      if (resolved == expectedSource || reportedSourceAlias)
      {
        foundSource = true;
        if (reportedSourceAlias) verified.push_back(resolved);
        continue;
      }
      std::error_code ec;
      if (!fs::is_regular_file(resolved, ec) || ec) return false;
      verified.push_back(resolved);
    }
    if (!foundSource) return false;
    dependencies.insert(dependencies.end(), verified.begin(), verified.end());
    return true;
  }

  std::optional<DependencyFile> read_compiler_dependency_file(const fs::path &path,
      CompilerDependencyFormat format, const fs::path &object, std::string &diagnostic)
  {
    diagnostic.clear();
    if (format == CompilerDependencyFormat::msvc_source_dependencies)
      return read_msvc_dependency_file(path, object, diagnostic);
    if (format != CompilerDependencyFormat::make)
    { diagnostic = "unsupported compiler dependency evidence format"; return std::nullopt; }
    auto parsed = read_dependency_file(path);
    if (!parsed) diagnostic = "invalid GNU-compatible compiler dependency evidence";
    return parsed;
  }

  bool compiler_dependency_file_matches(const fs::path &path, CompilerDependencyFormat format,
      const fs::path &source, const fs::path &object, std::vector<fs::path> &dependencies, std::string &diagnostic)
  {
    diagnostic.clear();
    if (format == CompilerDependencyFormat::msvc_source_dependencies)
      return msvc_dependency_file_matches(path, source, object, dependencies, diagnostic);
    if (format != CompilerDependencyFormat::make)
    { diagnostic = "unsupported compiler dependency evidence format"; return false; }
    if (dependency_file_matches(path, source, object, dependencies)) return true;
    diagnostic = "invalid GNU-compatible compiler dependency evidence"; return false;
  }

  fs::path dependency_file_for_object(const fs::path &objectPath)
  {
    fs::path out = objectPath;
    out.replace_extension(".d");
    return out;
  }

} // namespace vix::engine
