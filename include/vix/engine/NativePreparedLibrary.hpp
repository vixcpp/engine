#ifndef VIX_ENGINE_NATIVE_PREPARED_LIBRARY_HPP
#define VIX_ENGINE_NATIVE_PREPARED_LIBRARY_HPP

#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/NativeBuildState.hpp>
#include <utility>

namespace vix::engine { class Engine; }
namespace vix::engine::native
{
  struct NativePreparedLibraryData
  {
    std::filesystem::path sourceRoot;
    std::string localName;
    NativePlannedArtifact artifact;
    // Windows links the import library and loads the distinct DLL image.
    std::filesystem::path linkFile;
    NativeLanguage language{NativeLanguage::cxx};
    std::string profile;
    SanitizerMode diagnosticMode{SanitizerMode::None};
    NativeToolchainIdentity toolchain;
    // Digest only: a closed target environment can contain private values.
    // Inherited environments remain bound by the existing input snapshots.
    std::optional<std::string> closedEnvironmentIdentity;
    std::optional<NativeSdkUsage> sdkUsage;
    std::vector<IncludeRequirement> generatedIncludes;
    std::vector<CompileDefinitions> pathDefinitions;
    std::optional<NativeImportedRuntime> runtime;
    std::set<std::string> runtimeDirectoryAliases;
    std::vector<std::shared_ptr<const NativeBuildInputSnapshot>> inputs;
  };

  // An owned view of one successful Engine publication. Provider trust policy
  // remains outside Engine. The observations must still match before every
  // dependent execution; holding this handle does not freeze the filesystem.
  class NativePreparedLibrary
  {
  public:
    [[nodiscard]] const NativePreparedLibraryData &data() const noexcept { return data_; }
  private:
    friend class vix::engine::Engine;
    explicit NativePreparedLibrary(NativePreparedLibraryData data) : data_(std::move(data)) {}
    NativePreparedLibraryData data_;
  };
}
#endif
