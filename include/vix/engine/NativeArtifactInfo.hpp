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
  struct NativeAppleBuildVersion
  {
    // Mach-O platform IDs (1 is macOS). Packed versions use major:16,
    // minor:8, patch:8 bits; an absent/zero SDK does not identify an SDK tree.
    std::uint32_t platform{0}, minimumVersion{0}, sdkVersion{0};
    bool operator==(const NativeAppleBuildVersion &) const = default;
  };
  enum class NativeAppleLibraryKind { identity, load, weak, reexport, upward, lazy, rpath };
  struct NativeAppleLibraryReference
  {
    NativeAppleLibraryKind kind;
    // Observed loader data, not an authorization to open this path.
    std::string name;
    bool operator==(const NativeAppleLibraryReference &) const = default;
  };
  struct NativeMachineInfo
  {
    NativeObjectFormat format;
    std::optional<NativeArchitecture> architecture;
    std::optional<std::uint32_t> pointerBytes;
    std::string byteOrder;
    // Observed LC_BUILD_VERSION / LC_VERSION_MIN_* facts. Multiple platforms
    // require the Mach-O MH_SIM_SUPPORT contract. Empty means unavailable.
    std::vector<NativeAppleBuildVersion> appleBuildVersions{};
    std::vector<NativeAppleLibraryReference> appleLibraries{};
    // Observed Mach-O file type; absent for other formats.
    std::optional<std::uint32_t> appleFileType{};
  };
  struct NativePeImage
  {
    bool dynamicLibrary{false};
    std::optional<std::string> exportName{};
    // Observed import and delay-import DLL names. Never opened by this reader.
    std::vector<std::string> imports{};
  };
  struct NativeArtifactInfo
  {
    std::vector<NativeMachineInfo> machines;
    bool archive{false};
    bool universal{false};
    // Header recognition does not establish runtime or C++ ABI compatibility.
    // Bitcode and WebAssembly without an unambiguous memory model retain
    // unknown widths; mixed-memory modules do not certify one C/C++ pointer ABI.
    bool machineEvidenceComplete{true};
    std::string issue;
    // DLL names reported by short COFF import members. These are evidence,
    // never filesystem paths to open. Traditional .idata objects and PE import
    // tables require separate runtime analysis; this is not a complete closure.
    std::vector<std::string> coffImportLibraries{};
    std::vector<NativePeImage> peImages{};
    // Raw .drectve sections, in object/archive-member order. These are owned
    // linker evidence, not commands to execute or an assertion that every
    // archive member will be selected. Preserve duplicates and original bytes;
    // only trailing NUL padding is removed. Consumers authorize interpretation.
    std::vector<std::string> coffLinkerDirectives{};
    [[nodiscard]] bool valid() const noexcept { return issue.empty(); }
  };
  // Reads bounded format headers, never executes a tool or maps a whole file.
  // Limits: 65,536 archive members/load commands, 64 universal slices, depth 3,
  // 256 distinct machine variants, 32 Apple platform facts, 16 MiB read.
  // WebAssembly: 65,536 sections/imports/memories, 4,096 bytes/import name.
  // COFF short imports: 4,096 bytes/string, 256 distinct DLL names.
  // PE: 64 images, 65,536 sections, 64 data directories, 256 import names,
  // 4,096 bytes/name and RVA-based delay imports; no loader/ABI simulation.
  // COFF: 65,536 section headers, 4,096 directive sections / 1 MiB combined
  // directive bytes, 4,096 bytes per indirect section name.
  // Mach-O: 256 library/path commands per variant, 4,096 bytes/string.
  // The caller binds these observations to its existing content fingerprint.
  [[nodiscard]] NativeArtifactInfo inspect_native_artifact(const std::filesystem::path &path);
  // Rejects demonstrated format/architecture contradictions. Unknown bitcode
  // machine facts still require validation by the selected linker; success is
  // not a complete binary validation or an ABI compatibility guarantee.
  [[nodiscard]] std::string native_artifact_target_issue(const NativeArtifactInfo &info,
      const NativeSourcePlatform &platform, bool requireArchive = false);
}
#endif
