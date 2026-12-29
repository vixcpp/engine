#ifndef VIX_ENGINE_ANDROID_SDK_LAYOUT_HPP
#define VIX_ENGINE_ANDROID_SDK_LAYOUT_HPP
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/DependencyFile.hpp>
#include <algorithm>
#include <charconv>
#include <optional>
#include <string>
#include <vector>
namespace vix::engine::native::detail
{
  struct AndroidSdkLayout
  {
    std::string libraryTriple;
    unsigned api{0};
  };
  inline std::optional<AndroidSdkLayout> android_sdk_layout(std::string_view target)
  {
    const auto platform = native_source_platform_from_compiler_target(target);
    if (platform.operatingSystem != NativeOperatingSystem::android) return std::nullopt;
    const auto marker = target.rfind("android"); if (marker == target.npos) return std::nullopt;
    auto version = target.substr(marker + 7); if (version.starts_with("eabi")) version.remove_prefix(4);
    unsigned api = 0;
    const auto parsed = std::from_chars(version.data(), version.data() + version.size(), api);
    if (version.empty() || parsed.ec != std::errc{} || parsed.ptr != version.data() + version.size() || api == 0) return std::nullopt;
    const auto triple = platform.architecture == NativeArchitecture::aarch64 ? "aarch64-linux-android" :
        platform.architecture == NativeArchitecture::arm32 ? "arm-linux-androideabi" :
        platform.architecture == NativeArchitecture::x86_32 ? "i686-linux-android" :
        platform.architecture == NativeArchitecture::x86_64 ? "x86_64-linux-android" : "";
    if (!*triple) return std::nullopt;
    return AndroidSdkLayout{triple, api};
  }
  // Android Clang can omit a sysroot option in both cc1 and ld arguments.
  // Require its complete API/ABI/general search tuple AND actual CRT operands;
  // InstalledDir or a single directory name cannot establish an SDK selection.
  inline std::optional<std::filesystem::path> android_sdk_root_from_link_command(
      const std::vector<std::string> &arguments, const AndroidSdkLayout &layout)
  {
    namespace fs = std::filesystem;
    std::vector<fs::path> roots;
    for (std::size_t i = 1; i < arguments.size(); ++i)
      if (arguments[i] == "-L" && i + 1 < arguments.size()) roots.emplace_back(normalize_dependency_path(arguments[++i]));
      else if (arguments[i].starts_with("-L") && arguments[i].size() > 2) roots.emplace_back(normalize_dependency_path(arguments[i].substr(2)));
    if (roots.size() > 128) return std::nullopt;
    std::optional<fs::path> result;
    for (const auto &apiRoot : roots)
    {
      const auto abiRoot = apiRoot.parent_path(), libraryRoot = abiRoot.parent_path(), usr = libraryRoot.parent_path();
      if (!apiRoot.is_absolute() || apiRoot.filename() != std::to_string(layout.api) || abiRoot.filename() != layout.libraryTriple ||
          libraryRoot.filename() != "lib" || usr.filename() != "usr" ||
          std::find(roots.begin(), roots.end(), abiRoot) == roots.end() || std::find(roots.begin(), roots.end(), libraryRoot) == roots.end()) continue;
      const auto has = [&](const char *name) { return std::any_of(arguments.begin(), arguments.end(), [&](const auto &argument) {
        return normalize_dependency_path(fs::path{argument}) == apiRoot / name;
      }); };
      if (!has("crtbegin_dynamic.o") || !has("crtend_android.o")) continue;
      const auto sdk = usr.parent_path(); if (result && *result != sdk) return std::nullopt;
      result = sdk;
    }
    return result;
  }
}
#endif
