#ifndef VIX_ENGINE_NATIVE_TOOLCHAIN_ENVIRONMENT_HPP
#define VIX_ENGINE_NATIVE_TOOLCHAIN_ENVIRONMENT_HPP
#include <vix/engine/ExecutableLookup.hpp>
#include <vix/engine/Process.hpp>
namespace vix::engine { struct BuildTask; }
namespace vix::engine::native
{
  // An explicit, closed child environment (UTF-8 on Windows; bytes on POSIX). A null environment parameter on
  // existing native APIs retains their ordinary inherited-environment policy.
  struct NativeToolchainEnvironment
  {
    std::vector<std::pair<std::string, std::string>> variables;
    [[nodiscard]] std::optional<std::string> value(std::string_view name) const;
    [[nodiscard]] ExecutableSearchEnvironment search() const;
    [[nodiscard]] std::string identity() const;
    [[nodiscard]] std::string issue() const;
    // Preserve command-specific overrides (for example a probe's locale).
    void apply(process::Command &command) const;
    void apply(BuildTask &task) const;
  };
  [[nodiscard]] std::optional<std::string> native_environment_value(
      const NativeToolchainEnvironment *environment, std::string_view name);
  // Inherited CC/CXX/AR and relative PATH entries belong to the caller's
  // working directory. A closed environment belongs to the supplied project
  // directory. Resolve once, before child tools change working directory.
  [[nodiscard]] std::optional<std::filesystem::path> resolve_native_environment_tool(
      std::string_view variable, const std::filesystem::path &fallback,
      const std::filesystem::path &projectRoot,
      const NativeToolchainEnvironment *environment);
  [[nodiscard]] std::optional<std::filesystem::path> resolve_native_executable(
      const std::filesystem::path &name, const std::filesystem::path &workingDirectory,
      const NativeToolchainEnvironment *environment);
}
#endif
