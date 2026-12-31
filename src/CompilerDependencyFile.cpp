/**
 *
 *  @file CompilerDependencyFile.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2026, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 *
 *  Native compiler dependency evidence dispatch
 *
 */

#include <vix/engine/DependencyFile.hpp>

namespace vix::engine
{
  std::optional<DependencyFile> parse_compiler_dependency_file_text(const std::string &text,
      CompilerDependencyFormat format, const fs::path &object, std::string &diagnostic, const fs::path &path)
  {
    diagnostic.clear();
    if (format == CompilerDependencyFormat::msvc_source_dependencies)
      return parse_msvc_dependency_file_text(text, object, diagnostic, path);
    if (format != CompilerDependencyFormat::make)
    { diagnostic = "unsupported compiler dependency evidence format"; return std::nullopt; }
    auto parsed = parse_dependency_file_text(text, path);
    if (!parsed) diagnostic = "invalid GNU-compatible compiler dependency evidence";
    return parsed;
  }

  bool parsed_compiler_dependency_file_matches(const DependencyFile &report, CompilerDependencyFormat format,
      const fs::path &source, const fs::path &object, std::vector<fs::path> &dependencies, std::string &diagnostic)
  {
    diagnostic.clear();
    if (format == CompilerDependencyFormat::msvc_source_dependencies)
    {
      if (report.target != object)
      { diagnostic = "MSVC dependency evidence has a different output-object binding"; return false; }
      return parsed_msvc_dependency_file_matches(report, source, dependencies, diagnostic);
    }
    if (format != CompilerDependencyFormat::make)
    { diagnostic = "unsupported compiler dependency evidence format"; return false; }
    if (parsed_dependency_file_matches(report, source, object, dependencies)) return true;
    diagnostic = "invalid GNU-compatible compiler dependency evidence"; return false;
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

} // namespace vix::engine
