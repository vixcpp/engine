#include <vix/engine/NativeToolchainEnvironment.hpp>
#include <vix/engine/BuildTask.hpp>
#include <vix/engine/ContentHash.hpp>
#include "NativeEnvironmentValue.hpp"
#include "WindowsEnvironment.hpp"
#include <algorithm>
#include <map>
namespace vix::engine::native
{
  namespace
  {
    std::string key(std::string_view name)
    {
      std::string result{name};
#ifdef _WIN32
      for (auto &c : result) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
#endif
      return result;
    }
    bool same_name(std::string_view left, std::string_view right)
    {
#ifdef _WIN32
      return vix::engine::detail::windows_environment_name_equal(left, right);
#else
      return left == right;
#endif
    }
    template<class Command> void apply_environment(Command &command,
        const std::vector<std::pair<std::string, std::string>> &environment)
    {
      const auto overrides = std::move(command.environment);
      command.environment = environment; command.inheritEnvironment = false;
      for (const auto &[name, value] : overrides)
      {
        const auto found = std::find_if(command.environment.begin(), command.environment.end(), [&](const auto &entry) { return same_name(entry.first, name); });
        if (found != command.environment.end()) found->second = value;
        else command.environment.emplace_back(name, value);
      }
    }
  }
  std::optional<std::string> NativeToolchainEnvironment::value(std::string_view name) const
  {
    const auto found = std::find_if(variables.begin(), variables.end(), [&](const auto &entry) { return same_name(entry.first, name); });
    return found == variables.end() ? std::nullopt : std::optional{found->second};
  }
  ExecutableSearchEnvironment NativeToolchainEnvironment::search() const
  { return {value("PATH"), value("PATHEXT")}; }
  std::string NativeToolchainEnvironment::issue() const
  {
    if (variables.size() > 256) return "native toolchain environment exceeds 256 entries";
#ifdef _WIN32
    std::map<std::wstring, std::string_view, vix::engine::detail::WindowsEnvironmentNameLess> names;
#else
    std::map<std::string_view, std::string_view> names;
#endif
    std::size_t bytes = 0;
    for (const auto &[name, value] : variables)
    {
      if (name.empty() || name.size() > 1024 || name.find('=') != std::string::npos ||
          name.find('\0') != std::string::npos || value.find('\0') != std::string::npos)
        return "native toolchain environment contains an invalid variable";
#ifdef _WIN32
      const auto nativeName = vix::engine::detail::windows_environment_text(name);
      if (!nativeName || !vix::engine::detail::windows_environment_text(value))
        return "native toolchain environment requires valid UTF-8";
      if (!names.emplace(*nativeName, value).second)
#else
      if (!names.emplace(name, value).second)
#endif
        return "native toolchain environment contains a duplicate variable";
      if (name.size() > 1024 * 1024 - bytes) return "native toolchain environment exceeds 1 MiB";
      bytes += name.size();
      if (value.size() > 1024 * 1024 - bytes) return "native toolchain environment exceeds 1 MiB";
      bytes += value.size();
    }
    return {};
  }
  std::string NativeToolchainEnvironment::identity() const
  {
    if (!issue().empty()) return {};
    std::map<std::string, std::string_view> ordered;
    for (const auto &[name, value] : variables) ordered.emplace(key(name), value);
    std::string material{"vix.native-closed-environment.v1;"};
    for (const auto &[name, value] : ordered)
      material += std::to_string(name.size()) + ":" + name + std::to_string(value.size()) + ":" + std::string{value};
    return sha256_hex(material);
  }
  void NativeToolchainEnvironment::apply(process::Command &command) const { apply_environment(command, variables); }
  void NativeToolchainEnvironment::apply(BuildTask &task) const { apply_environment(task, variables); }
  std::optional<std::string> native_environment_value(const NativeToolchainEnvironment *environment, std::string_view name)
  {
    if (environment) return environment->value(name);
    return detail::inherited_environment_value(name);
  }
  std::optional<std::filesystem::path> resolve_native_environment_tool(
      std::string_view variable, const std::filesystem::path &fallback,
      const std::filesystem::path &projectRoot, const NativeToolchainEnvironment *environment)
  {
    const auto configured = native_environment_value(environment, variable);
    const auto command = configured && !configured->empty()
        ? detail::native_environment_path(*configured) : fallback;
    std::error_code error;
    const auto origin = environment ? projectRoot : std::filesystem::current_path(error);
    if (error) return std::nullopt;
    return resolve_native_executable(command, origin, environment);
  }
  std::optional<std::filesystem::path> resolve_native_executable(const std::filesystem::path &name,
      const std::filesystem::path &workingDirectory, const NativeToolchainEnvironment *environment)
  {
    return environment ? resolve_executable_on_path(name, workingDirectory, environment->search()) :
        resolve_executable_on_path(name, workingDirectory);
  }
}
