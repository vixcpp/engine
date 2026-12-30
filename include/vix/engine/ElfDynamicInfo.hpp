#ifndef VIX_ENGINE_ELFDYNAMICINFO_HPP
#define VIX_ENGINE_ELFDYNAMICINFO_HPP

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vix::engine::native { struct NativeSourcePlatform; }

namespace vix::engine
{
  // Shared ELF path-list semantics; records can contain colon-separated entries.
  [[nodiscard]] bool elf_dynamic_search_path_contains(std::span<const std::string> records, std::string_view path);

  struct ElfDynamicInfo
  {
    std::vector<std::string> needed;
    std::vector<std::string> searchPaths;
    std::optional<std::string> soname;
    bool sharedLibrary{false}; // ET_DYN without PT_INTERP or DF_1_PIE.
    bool needs_library(std::string_view name) const;
    bool has_search_path(std::string_view path) const;
  };

  // Inspect the linker's actual dynamic dependencies. This reader currently
  // qualifies little-endian Linux host ELF64 on x86-64 and AArch64; callers
  // retain a truthful fallback elsewhere.
  std::optional<ElfDynamicInfo> inspect_elf_dynamic(
      const std::filesystem::path &binary, std::string &diagnostic);

  // Explicit Linux/Android target inspection, independent of the running OS.
  // Supports ELF32/ELF64 and both byte orders for recognized target machines;
  // x86 still requires its conventional little-endian layout.
  // No target is executed and no runtime/ABI compatibility is inferred. The
  // caller binds parsed metadata to its own content/observation contract.
  // Bounds: 1,024 program headers, 1 MiB dynamic data, 16 MiB string table,
  // 256 dependencies, 16 search paths and 8 KiB per retained string.
  std::optional<ElfDynamicInfo> inspect_elf_dynamic(const std::filesystem::path &binary,
      const native::NativeSourcePlatform &target, std::string &diagnostic);
}

#endif
