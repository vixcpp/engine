#include <vix/engine/NativeUsage.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <iostream>
#include <stdexcept>
namespace n = vix::engine::native;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
}
int main()
{
  try
  {
    struct Case { const char *triple; n::NativeOperatingSystem os; n::NativeArchitecture arch; const char *library; };
    for (const auto &test : {
        Case{"x86_64-pc-linux-gnu", n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64, "libstdc++"},
        Case{"x86_64-pc-windows-msvc", n::NativeOperatingSystem::windows, n::NativeArchitecture::x86_64, "msvc-stl"},
        Case{"arm64-apple-macos11.0", n::NativeOperatingSystem::macos, n::NativeArchitecture::aarch64, "libc++"},
        Case{"aarch64-none-linux-android21", n::NativeOperatingSystem::android, n::NativeArchitecture::aarch64, "libc++"},
        Case{"wasm32-wasi", n::NativeOperatingSystem::wasi, n::NativeArchitecture::wasm32, "libc++"}})
    {
      n::NativeSdkUsage usage; usage.targetPlatform = {test.os, test.arch}; usage.compilerTarget = test.triple; usage.cxxStandardLibrary = test.library;
      n::NativeToolchainIdentity tools; tools.compilerTarget = test.triple; tools.cxxStandardLibrary = test.library;
      const auto target = n::native_source_platform_from_compiler_target(test.triple);
      require(n::native_sdk_target_issue(usage, target, &tools).empty(), "matching declared SDK facts were not admitted");
      const auto identity = n::native_sdk_target_identity(usage);
      auto changed = usage; changed.targetPlatform.architecture = test.arch == n::NativeArchitecture::x86_64 ? n::NativeArchitecture::aarch64 : n::NativeArchitecture::x86_64;
      require(n::native_sdk_target_issue(changed, target, &tools).find("architecture") != std::string::npos &&
          n::native_sdk_target_identity(changed) != identity, "contradictory SDK machine facts retained validity or cache identity");
      changed = usage; changed.cxxStandardLibrary = std::string_view{test.library} == "libstdc++" ? "libc++" : "libstdc++";
      require(n::native_sdk_target_issue(changed, target, &tools).find("standard library") != std::string::npos &&
          n::native_sdk_target_identity(changed) != identity, "SDK/tool standard library contradiction was silently admitted");
      changed = usage; changed.targetPlatform.architecture.reset();
      require(n::native_sdk_target_issue(changed, target, &tools).find("both") != std::string::npos, "partial declared SDK target was guessed");
      changed = usage; changed.compilerTarget = "unknown-target";
      require(n::native_sdk_target_issue(changed, target, &tools).find("compiler target") != std::string::npos, "malformed SDK compiler target was accepted");
      require(!n::native_sdk_target_issue(usage, {}, &tools).empty(), "SDK admission invented unknown selected machine facts");
    }
    n::NativeSdkUsage legacy;
    require(n::native_sdk_target_issue(legacy, n::native_host_source_platform()).empty() && n::native_sdk_target_identity(legacy).empty(),
        "legacy host-only SDK usage changed its contract or cache identity");
    auto foreign = n::native_host_source_platform();
    foreign.operatingSystem = foreign.operatingSystem == n::NativeOperatingSystem::windows ? n::NativeOperatingSystem::linux_ : n::NativeOperatingSystem::windows;
    require(n::native_sdk_target_issue(legacy, foreign).find("target-aware") != std::string::npos, "legacy host SDK became a foreign provider");
    n::NativeSdkUsage versioned; versioned.targetPlatform = {n::NativeOperatingSystem::android, n::NativeArchitecture::aarch64};
    versioned.compilerTarget = "aarch64-none-linux-android24";
    n::NativeToolchainIdentity tools; tools.compilerTarget = "aarch64-none-linux-android21";
    require(n::native_sdk_target_issue(versioned, versioned.targetPlatform, &tools).find("OS/API version") != std::string::npos,
        "explicit SDK API identity was silently replaced by a different selected toolchain API");
    n::NativeSdkUsage compiled; compiled.targetPlatform = n::native_host_source_platform(); compiled.cxxStandardLibrary = "libc++";
    n::NativeSdkComponent library; library.kind = "static"; compiled.components.emplace("compiled", library);
    require(n::native_sdk_target_issue(compiled, compiled.targetPlatform).find("observed") != std::string::npos,
        "compiled SDK C++ library claim was trusted without observed tool facts");
    compiled.targetPlatform = foreign; compiled.cxxStandardLibrary.clear();
    require(n::native_sdk_target_issue(compiled, foreign).find("declared C++") != std::string::npos,
        "foreign compiled SDK without C++ library facts bypassed compatibility admission");
    std::cout << checks << " SDK target admission checks passed; fixtures are not platform qualification\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
