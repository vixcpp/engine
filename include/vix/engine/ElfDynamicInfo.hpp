#ifndef VIX_ENGINE_ELFDYNAMICINFO_HPP
#define VIX_ENGINE_ELFDYNAMICINFO_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vix::engine
{
  struct ElfDynamicInfo
  {
    std::vector<std::string> needed;
    std::vector<std::string> searchPaths;
    std::optional<std::string> soname;
    bool sharedLibrary{false}; // ET_DYN without a process interpreter (not PIE).
    bool needs_library(std::string_view name) const;
    bool has_search_path(std::string_view path) const;
  };

  // Inspect the linker's actual dynamic dependencies. This reader currently
  // qualifies little-endian Linux host ELF64 on x86-64 and AArch64; callers
  // retain a truthful fallback elsewhere.
  std::optional<ElfDynamicInfo> inspect_elf_dynamic(
      const std::filesystem::path &binary, std::string &diagnostic);
}

#endif
