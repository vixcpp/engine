#ifndef VIX_ENGINE_NATIVE_ARTIFACT_INFO_HPP
#define VIX_ENGINE_NATIVE_ARTIFACT_INFO_HPP
#include <vix/engine/NativeSourceSelection.hpp>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace vix::engine::native
{
  enum class NativeObjectFormat { elf, coff, pe, macho, wasm, llvm_bitcode };
  struct NativeMachineInfo
  {
    NativeObjectFormat format;
    std::optional<NativeArchitecture> architecture;
    std::optional<std::uint32_t> pointerBytes;
    std::string byteOrder;
  };
  struct NativeArtifactInfo
  {
    std::vector<NativeMachineInfo> machines;
    bool archive{false};
    bool universal{false};
    // Header recognition does not establish runtime or C++ ABI compatibility.
    // Bitcode and WebAssembly without machine evidence retain unknown widths.
    bool machineEvidenceComplete{true};
    std::string issue;
    [[nodiscard]] bool valid() const noexcept { return issue.empty(); }
  };
  // Reads bounded format headers, never executes a tool or maps a whole file.
  // Limits: 65,536 archive members, 64 universal slices, depth 3, 16 MiB read.
  // The caller binds these observations to its existing content fingerprint.
  [[nodiscard]] NativeArtifactInfo inspect_native_artifact(const std::filesystem::path &path);
  // Rejects demonstrated format/architecture contradictions. Unknown bitcode
  // machine facts still require validation by the selected linker; success is
  // not a complete binary validation or an ABI compatibility guarantee.
  [[nodiscard]] std::string native_artifact_target_issue(const NativeArtifactInfo &info,
      const NativeSourcePlatform &platform, bool requireArchive = false);
}
#endif
