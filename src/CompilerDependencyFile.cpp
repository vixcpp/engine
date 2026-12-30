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
