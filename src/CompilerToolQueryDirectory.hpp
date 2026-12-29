#ifndef VIX_ENGINE_COMPILER_TOOL_QUERY_DIRECTORY_HPP
#define VIX_ENGINE_COMPILER_TOOL_QUERY_DIRECTORY_HPP
#include <chrono>
#include <filesystem>
#include <string>
#include <system_error>
namespace vix::engine::native::detail
{
    // A selected compiler wrapper may ignore -###. Even then its explicit
    // output belongs to this operation, never to the project source tree.
    struct CompilerToolQueryDirectory
    {
      std::filesystem::path path;
      CompilerToolQueryDirectory()
      {
        namespace fs = std::filesystem;
        std::error_code error;
        const auto parent = fs::temp_directory_path(error);
        if (error) return;
        for (unsigned attempt = 0; attempt < 100; ++attempt)
        {
          const auto candidate = parent / ("vix-compiler-tool-query-" +
              std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
          if (fs::create_directory(candidate, error)) { path = candidate; return; }
          if (error && error != std::errc::file_exists) return;
          error.clear();
        }
      }
      ~CompilerToolQueryDirectory()
      { if (!path.empty()) { std::error_code error; std::filesystem::remove_all(path, error); } }
      CompilerToolQueryDirectory(const CompilerToolQueryDirectory &) = delete;
      CompilerToolQueryDirectory &operator=(const CompilerToolQueryDirectory &) = delete;
    };


}
#endif
