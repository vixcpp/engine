#ifndef VIX_ENGINE_MSVC_COMPILER_FACTS_HPP
#define VIX_ENGINE_MSVC_COMPILER_FACTS_HPP
#include <vix/engine/NativeToolchain.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace vix::engine::native::detail
{
  struct MsvcCompilerFacts
  {
    std::string version, vendor, target, standardLibrary, material;
    NativeDataLayout layout;
  };
  // Owned probe source uses documented preprocessing and pragma-message
  // facilities. It never evaluates or runs a target executable. Its static
  // assertions verify the conventional Windows data model during compilation.
  [[nodiscard]] std::string msvc_compiler_probe_source(NativeLanguage language, NativeToolchainProbeMode mode);
  [[nodiscard]] std::optional<MsvcCompilerFacts> parse_msvc_compiler_facts(
      std::string_view evidence, NativeLanguage language, NativeToolchainProbeMode mode);
}
#endif
