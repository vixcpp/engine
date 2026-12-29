#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <cstdlib>
#include <bit>
#include <climits>
#include <iostream>
namespace n = vix::engine::native;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  void target(const char *triple, n::NativeOperatingSystem os, n::NativeArchitecture architecture)
  {
    const auto platform = n::native_source_platform_from_compiler_target(triple);
    require(platform.operatingSystem == os && platform.architecture == architecture, "compiler target facts were decoded incorrectly");
  }
}
int main()
{
  using O = n::NativeOperatingSystem; using A = n::NativeArchitecture;
  target("x86_64-linux-gnu", O::linux_, A::x86_64);
  target("x86_64-unknown-linux-gnu", O::linux_, A::x86_64);
  target("aarch64-linux-gnu", O::linux_, A::aarch64);
  target("armv7a-linux-gnueabihf", O::linux_, A::arm32);
  target("thumbv7em-linux-gnueabi", O::linux_, A::arm32);
  target("i386-pc-linux-gnu", O::linux_, A::x86_32);
  target("riscv64-unknown-linux-gnu", O::linux_, A::riscv64);
  target("aarch64-linux-android35", O::android, A::aarch64);
  target("arm64-apple-darwin24.0.0", O::macos, A::aarch64);
  target("x86_64-apple-macosx14.0", O::macos, A::x86_64);
  target("x86_64-pc-windows-msvc", O::windows, A::x86_64);
  target("x86_64-w64-mingw32", O::windows, A::x86_64);
  target("wasm32-wasip1", O::wasi, A::wasm32);
  target("wasm64-unknown-wasi", O::wasi, A::wasm64);
  for (const auto *invalid : {"", "x86_64", "x86_64/linux/gnu", "x86_64-linux\ngnu"})
  { const auto platform = n::native_source_platform_from_compiler_target(invalid); require(!platform.operatingSystem && !platform.architecture, "malformed triple was accepted"); }
  require(!n::native_source_platform_from_compiler_target("armvfoo-linux-gnu").architecture, "an unknown architecture was invented");
  require(!n::native_source_platform_from_compiler_target("x86_64-linux-windows").operatingSystem, "conflicting operating systems were guessed");
  require(n::native_source_platform_from_compiler_target("x86_64-linux-androidfoo").operatingSystem != O::android, "an unknown runtime suffix was classified as Android");
  require(!n::native_source_platform_from_compiler_target(std::string(257, 'a')).architecture, "triple length limit was ignored");
  n::NativeToolchainIdentity compiler; compiler.compilerFamily = "gcc"; compiler.compilerTarget = "aarch64-linux-gnu";
  const n::NativeSourcePlatform arm{O::linux_, A::aarch64}, x86{O::linux_, A::x86_64};
  require(n::native_linux_toolchain_matches(compiler, arm) && !n::native_linux_toolchain_matches(compiler, x86), "cross compiler did not match its declared architecture");
  compiler.compilerTarget = "aarch64-linux-android35";
  require(!n::native_linux_toolchain_matches(compiler, arm), "Android was treated as a Linux runtime");
  compiler.compilerTarget = "aarch64-linux-gnu"; compiler.compilerFamily = "msvc";
  require(!n::native_linux_toolchain_matches(compiler, arm), "unsupported compiler family was accepted by a GNU backend");
  n::NativeToolchainIdentity host;
  host.compilerFamily = "clang";
  const auto hostPlatform = n::native_host_source_platform();
  if (hostPlatform.operatingSystem == O::linux_ && hostPlatform.architecture == A::x86_64)
  {
    host.compilerTarget = "x86_64-unknown-linux-gnu";
    host.dataLayout = {static_cast<std::uint32_t>(sizeof(void *)), static_cast<std::uint32_t>(sizeof(long)), CHAR_BIT,
        std::endian::native == std::endian::little ? "little" : "big", "unknown"};
    require(n::native_linux_host_toolchain_compatible(host), "matching observed host data layout was rejected");
    const auto material = n::native_toolchain_identity_material(host);
    const auto context = n::make_native_build_state_context(".", "debug", "host", host, "native-engine", vix::engine::SanitizerMode::None);
    for (unsigned kind = 0; kind < 4; ++kind)
    {
      auto different = host;
      if (kind == 0) different.dataLayout.pointerBytes = sizeof(void *) == 8 ? 4 : 8;
      if (kind == 1) different.dataLayout.longBytes = sizeof(long) == 8 ? 4 : 8;
      if (kind == 2) different.dataLayout.byteOrder = host.dataLayout.byteOrder == "little" ? "big" : "little";
      if (kind == 3) different.dataLayout = {};
      require(!n::native_linux_host_toolchain_compatible(different), "incompatible compiler data layout was accepted for host execution");
      require(n::native_toolchain_identity_material(different) != material, "data layout was omitted from compiler identity");
      require(n::make_native_build_state_context(".", "debug", "host", different, "native-engine", vix::engine::SanitizerMode::None).id != context.id,
          "different data layouts reused a native build context");
    }
    require(n::native_build_context_metadata(context, "").find(host.dataLayout.identity()) != std::string::npos,
        "context metadata omitted the observed data layout");
  }
  n::NativeProject project; project.format = 2; project.name = "target-language";
  n::NativeTarget app; app.name = "app";
  app.sourceGroups = {{{"arm.c"}, {O::linux_}, {A::aarch64}}, {{"host.cpp"}, {O::linux_}, {A::x86_64}}};
  project.targets.push_back(app);
  const auto armLanguages = n::native_source_languages(project, {}, "app", {}, false, &arm);
  const auto x86Languages = n::native_source_languages(project, {}, "app", {}, false, &x86);
  require(armLanguages.valid() && armLanguages.c && !armLanguages.cxx && x86Languages.valid() && !x86Languages.c && x86Languages.cxx,
      "source-language discovery used host facts instead of supplied target facts");
  std::cout << "native toolchain target tests passed\n";
}
