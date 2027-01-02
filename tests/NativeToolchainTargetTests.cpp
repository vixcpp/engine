#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeBuildControls.hpp>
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
  {
    n::NativeToolchainIdentity tool;
    tool.compilerFamily = "msvc"; tool.compilerTarget = "x86_64-pc-windows-msvc";
    const auto baseline = n::native_toolchain_identity_material(tool);
    tool.buildEnvironmentIdentity = "declared-compiler-options-A";
    const auto configured = n::native_toolchain_identity_material(tool);
    tool.buildEnvironmentIdentity = "declared-compiler-options-B";
    require(configured != baseline && n::native_toolchain_identity_material(tool) != configured,
        "declared compiler environment was lost from independent toolchain identity material");
    tool.buildEnvironmentIdentity.clear();
    require(n::native_toolchain_identity_material(tool) == baseline,
        "absent compiler environment changed existing toolchain identity material");
  }
  {
    for (const auto &[triple, architecture] : {std::pair{"i686-pc-windows-msvc", A::x86_32},
        {"x86_64-pc-windows-msvc", A::x86_64}, {"aarch64-pc-windows-msvc", A::aarch64}})
    {
      n::NativeToolchainIdentity tool;
      tool.compilerFamily = "msvc"; tool.compilerTarget = triple;
      tool.dataLayout = {architecture == A::x86_32 ? 4u : 8u, 4, 8, "little", "unknown"};
      const n::NativeSourcePlatform platform{O::windows, architecture};
      require(n::native_msvc_toolchain_matches(tool, platform) && n::native_toolchain_matches(tool, platform) &&
          !n::native_gnu_toolchain_matches(tool, platform), "MSVC metadata admission lost its command dialect or conventional data model");
      require(!n::native_toolchain_matches(tool, {O::linux_, architecture}) &&
          !n::native_toolchain_matches(tool, {O::windows, architecture == A::aarch64 ? A::x86_64 : A::aarch64}),
          "MSVC facts admitted a contradictory platform or architecture");
      auto changed = tool; changed.dataLayout.longBytes = 8;
      require(!n::native_toolchain_matches(changed, platform), "MSVC metadata silently selected the host LP64 data model");
      changed = tool; changed.dataLayout.pointerBytes = architecture == A::x86_32 ? 8u : 4u;
      require(!n::native_toolchain_matches(changed, platform), "MSVC metadata ignored contradictory pointer width");
      changed = tool; changed.dataLayout.byteOrder = "big";
      require(!n::native_toolchain_matches(changed, platform), "MSVC metadata ignored contradictory byte order");
      changed = tool; changed.compilerFamily = "unknown";
      require(!n::native_toolchain_matches(changed, platform), "unknown driver dialect was admitted as MSVC");
      for (const auto suffix : {"msvc19.42.34433", "msvc19"})
      {
        changed = tool; changed.compilerTarget = std::string{triple}.substr(0, std::string_view{triple}.rfind('-') + 1) + suffix;
        require(n::native_msvc_toolchain_matches(changed, platform), "versioned conventional MSVC ABI was rejected");
      }
      for (const auto suffix : {"gnu", "msvc.", "msvc19.", "msvc19..42", "msvc19bad", "msvcx"})
      {
        changed = tool; changed.compilerTarget = std::string{triple}.substr(0, std::string_view{triple}.rfind('-') + 1) + suffix;
        require(!n::native_toolchain_matches(changed, platform), "MSVC driver facts admitted a different or malformed ABI");
      }
    }
  }
  {
    n::NativeToolchainIdentity missing;
    auto finding = n::native_toolchain_observation_diagnostic(missing, n::NativeLanguage::c);
    require(finding && finding->domainCode == "compiler_missing" && finding->category == vix::diagnostics::Category::toolchain &&
        finding->severity == vix::diagnostics::Severity::error && finding->title.starts_with("native C compilation requires"),
        "missing compiler was confused with a demonstrated target/data-layout mismatch");
    missing.compilerPath = "configured-compiler"; missing.compilerProgramsIssue = "incomplete driver evidence";
    finding = n::native_toolchain_observation_diagnostic(missing, n::NativeLanguage::cxx);
    require(finding && finding->domainCode == "compiler_program_observation" && finding->title.find("incomplete driver evidence") != std::string::npos,
        "compiler program observation failure lost its common diagnostic and original reason");
    missing.compilerProgramsIssue.clear();
    finding = n::native_toolchain_observation_diagnostic(missing, n::NativeLanguage::c);
    require(finding && finding->domainCode == "compiler_facts_unavailable", "unobserved compiler facts were interpreted as an ABI contradiction");
  }
  target("x86_64-linux-gnu", O::linux_, A::x86_64);
  target("x86_64-unknown-linux-gnu", O::linux_, A::x86_64);
  target("aarch64-linux-gnu", O::linux_, A::aarch64);
  target("armv7a-linux-gnueabihf", O::linux_, A::arm32);
  target("thumbv7em-linux-gnueabi", O::linux_, A::arm32);
  target("i386-pc-linux-gnu", O::linux_, A::x86_32);
  target("riscv64-unknown-linux-gnu", O::linux_, A::riscv64);
  target("aarch64-linux-android35", O::android, A::aarch64);
  target("armv7-none-linux-androideabi21", O::android, A::arm32);
  target("arm64-apple-darwin24.0.0", O::macos, A::aarch64);
  target("x86_64-apple-macosx14.0", O::macos, A::x86_64);
  target("x86_64-apple-macos11.0", O::macos, A::x86_64);
  target("arm64-apple-macos11.0.0", O::macos, A::aarch64);
  for (const auto *version : {"macos.", "macos11.", "macos11..0", "macos11.0.0.1", "darwin24..0", "macosx14.bad"})
    require(!n::native_source_platform_from_compiler_target(std::string{"arm64-apple-"} + version).operatingSystem,
        "malformed Apple platform version was accepted");
  target("x86_64-pc-windows-msvc", O::windows, A::x86_64);
  target("x86_64-w64-mingw32", O::windows, A::x86_64);
  target("wasm32-wasip1", O::wasi, A::wasm32);
  target("wasm64-unknown-wasi", O::wasi, A::wasm64);
  require(n::native_compiler_targets_equivalent("aarch64-unknown-linux-android21", "aarch64-none-linux-android21") &&
      n::native_compiler_targets_equivalent("x86_64-linux-gnu", "x86_64-pc-linux-gnu"), "conventional target vendor spellings were treated as an ABI difference");
  for (const auto *different : {"aarch64-linux-android24", "aarch64-linux-gnu", "armv7a-linux-android21", "aarch64-linux-android"})
    require(!n::native_compiler_targets_equivalent("aarch64-linux-android21", different), "an API, ABI or architecture contradiction was normalized away");
  require(!n::native_compiler_targets_equivalent("wasm32-wasip1", "wasm32-wasip2") &&
      !n::native_compiler_targets_equivalent("x86_64-linux-gnux32", "x86_64-linux-gnu") &&
      !n::native_compiler_targets_equivalent("invalid", "invalid"), "unknown or incompatible targets were declared equivalent");
  for (const auto *invalid : {"", "x86_64", "x86_64/linux/gnu", "x86_64-linux\ngnu"})
  { const auto platform = n::native_source_platform_from_compiler_target(invalid); require(!platform.operatingSystem && !platform.architecture, "malformed triple was accepted"); }
  require(!n::native_source_platform_from_compiler_target("armvfoo-linux-gnu").architecture, "an unknown architecture was invented");
  require(!n::native_source_platform_from_compiler_target("x86_64-linux-windows").operatingSystem, "conflicting operating systems were guessed");
  require(n::native_source_platform_from_compiler_target("x86_64-linux-androidfoo").operatingSystem != O::android, "an unknown runtime suffix was classified as Android");
  require(n::native_source_platform_from_compiler_target("armv7-linux-androideabifoo").operatingSystem != O::android &&
      n::native_source_platform_from_compiler_target("x86_64-linux-androideabi21").operatingSystem != O::android,
      "invalid ARM Android ABI suffix was accepted");
  require(!n::native_source_platform_from_compiler_target(std::string(257, 'a')).architecture, "triple length limit was ignored");
  n::NativeToolchainIdentity compiler; compiler.compilerFamily = "gcc"; compiler.compilerTarget = "aarch64-linux-gnu";
  compiler.dataLayout = {8, 8, 8, "little", "unknown"};
  const n::NativeSourcePlatform arm{O::linux_, A::aarch64}, x86{O::linux_, A::x86_64};
  require(n::native_linux_toolchain_matches(compiler, arm) && !n::native_linux_toolchain_matches(compiler, x86), "cross compiler did not match its declared architecture");
  compiler.compilerTarget = "aarch64-linux-android35";
  require(!n::native_linux_toolchain_matches(compiler, arm), "Android was treated as a Linux runtime");
  compiler.compilerTarget = "aarch64-linux-gnu"; compiler.compilerFamily = "msvc";
  require(!n::native_linux_toolchain_matches(compiler, arm), "unsupported compiler family was accepted by a GNU backend");
  for (const auto *triple : {"x86_64-unknown-linux-gnu", "i686-linux-gnu", "aarch64-linux-gnu", "armv7a-linux-gnueabihf",
      "riscv64-linux-gnu", "x86_64-pc-windows-msvc", "i686-w64-mingw32", "arm64-apple-darwin", "wasm32-wasi", "wasm64-wasi"})
  {
    const auto platform = n::native_source_platform_from_compiler_target(triple);
    const bool narrow = platform.architecture == A::x86_32 || platform.architecture == A::arm32 || platform.architecture == A::wasm32;
    n::NativeToolchainIdentity observed;
    observed.compilerFamily = "clang"; observed.compilerTarget = triple;
    observed.dataLayout = {narrow ? 4u : 8u, narrow || platform.operatingSystem == O::windows ? 4u : 8u, 8, "little", "unknown"};
    require(n::native_gnu_toolchain_matches(observed, platform), "a conventional target data layout was rejected");
    for (unsigned field = 0; field < 5; ++field)
    {
      auto inconsistent = observed;
      if (field == 0) inconsistent.dataLayout.pointerBytes = narrow ? 8 : 4;
      if (field == 1) inconsistent.dataLayout.longBytes = observed.dataLayout.longBytes == 8 ? 4 : 8;
      if (field == 2) inconsistent.dataLayout.charBits = 16;
      if (field == 3) inconsistent.dataLayout = {};
      if (field == 4) inconsistent.dataLayout.byteOrder = platform.architecture == A::x86_32 || platform.architecture == A::x86_64 ||
          platform.architecture == A::wasm32 || platform.architecture == A::wasm64 ? "big" : "unknown";
      require(!n::native_gnu_toolchain_matches(inconsistent, platform), "a target triple hid incompatible observed machine widths");
    }
  }
  compiler.compilerFamily = "gcc"; compiler.compilerTarget = "x86_64-linux-gnux32";
  compiler.dataLayout = {4, 4, 8, "little", "unknown"};
  require(!n::native_gnu_toolchain_matches(compiler, x86), "x32 silently inherited the conventional x86_64 backend contract");
  compiler.dataLayout = {8, 8, 8, "little", "unknown"};
  require(!n::native_gnu_toolchain_matches(compiler, x86), "contradictory x32 evidence was silently normalized to LP64");
  n::NativeToolchainIdentity host;
  host.compilerFamily = "clang";
  const auto hostPlatform = n::native_host_source_platform();
  if ((hostPlatform.operatingSystem == O::linux_ || hostPlatform.operatingSystem == O::macos) &&
      (hostPlatform.architecture == A::x86_64 || hostPlatform.architecture == A::aarch64))
  {
    host.compilerTarget = hostPlatform.operatingSystem == O::macos ?
        (hostPlatform.architecture == A::x86_64 ? "x86_64-apple-darwin24" : "arm64-apple-darwin24") :
        (hostPlatform.architecture == A::x86_64 ? "x86_64-unknown-linux-gnu" : "aarch64-unknown-linux-gnu");
    host.dataLayout = {static_cast<std::uint32_t>(sizeof(void *)), static_cast<std::uint32_t>(sizeof(long)), CHAR_BIT,
        std::endian::native == std::endian::little ? "little" : "big", "unknown"};
    require(n::native_host_toolchain_compatible(host) &&
        n::native_linux_host_toolchain_compatible(host) == (hostPlatform.operatingSystem == O::linux_),
        "matching host data layout was rejected or the legacy Linux-only contract changed");
    const auto material = n::native_toolchain_identity_material(host);
    const auto context = n::make_native_build_state_context(".", "debug", "host", host, "native-engine", vix::engine::SanitizerMode::None);
    for (unsigned kind = 0; kind < 4; ++kind)
    {
      auto different = host;
      if (kind == 0) different.dataLayout.pointerBytes = sizeof(void *) == 8 ? 4 : 8;
      if (kind == 1) different.dataLayout.longBytes = sizeof(long) == 8 ? 4 : 8;
      if (kind == 2) different.dataLayout.byteOrder = host.dataLayout.byteOrder == "little" ? "big" : "little";
      if (kind == 3) different.dataLayout = {};
      require(!n::native_host_toolchain_compatible(different) && !n::native_linux_host_toolchain_compatible(different),
          "incompatible compiler data layout was accepted for host execution");
      require(n::native_toolchain_identity_material(different) != material, "data layout was omitted from compiler identity");
      require(n::make_native_build_state_context(".", "debug", "host", different, "native-engine", vix::engine::SanitizerMode::None).id != context.id,
          "different data layouts reused a native build context");
    }
    require(n::native_build_context_metadata(context, "").find(host.dataLayout.identity()) != std::string::npos,
        "context metadata omitted the observed data layout");
  }
  n::NativeBuildControls controls;
  const n::NativeSourcePlatform linux64{O::linux_, A::x86_64};
  require(n::gnu_native_target_capability_issue(linux64, controls, vix::engine::SanitizerMode::None).empty(),
      "ordinary Linux native builds were excluded by target admission");
  for (const auto *triple : {"x86_64-pc-windows-msvc", "arm64-apple-darwin", "aarch64-linux-android24", "wasm32-unknown-wasi"})
  {
    const auto platform = n::native_source_platform_from_compiler_target(triple);
    for (const auto *emission : {"preprocessed", "assembly", "object", "dependencies", "preprocessed,assembly,object,dependencies"})
    {
      controls.emit = n::parse_native_artifact_selection(emission).kinds;
      require(n::gnu_native_target_capability_issue(platform, controls, vix::engine::SanitizerMode::None).empty(),
          "a supported foreign intermediate stage was excluded by target admission");
      require(n::gnu_native_target_capability_issue(platform, controls, vix::engine::SanitizerMode::None, true).empty(),
          "an uninstrumented compiler check was rejected before actual toolchain observation");
      for (const auto mode : {vix::engine::SanitizerMode::Address, vix::engine::SanitizerMode::Undefined,
          vix::engine::SanitizerMode::Thread, vix::engine::SanitizerMode::AddressUndefined})
        if (platform.operatingSystem == O::android || platform.operatingSystem == O::macos ||
            (platform.operatingSystem == O::windows && mode == vix::engine::SanitizerMode::Address))
          require(n::gnu_native_target_capability_issue(platform, controls, mode).empty(),
              "platform instrumentation admission did not defer runtime observation to the selected toolchain");
        else
          require(!n::gnu_native_target_capability_issue(platform, controls, mode).empty(),
              "unsupported instrumentation was inferred from an available compiler");
    }
    for (const auto *emission : {"artifact", "all", "disassembly", "link-map", "object,artifact"})
    {
      controls.emit = n::parse_native_artifact_selection(emission).kinds;
      require(n::gnu_native_target_capability_issue(platform, controls, vix::engine::SanitizerMode::None).empty(),
          "target-only admission must defer the archive/link operation kind to resolved targets");
    }
    controls.emit.reset();
    require(n::gnu_native_target_capability_issue(platform, controls, vix::engine::SanitizerMode::None).empty(),
        "implicit final emission must be checked against resolved target operation kinds");
  }
  require(n::gnu_native_target_capability_issue({O::android, A::aarch64}, {},
      vix::engine::SanitizerMode::Address, true).find("uninstrumented") != std::string::npos,
      "Android compiler checks lost their instrumentation admission policy");
  controls.emit = n::parse_native_artifact_selection("object").kinds;
  for (const auto arch : {A::arm32, A::x86_32})
    require(n::gnu_native_target_capability_issue({O::android, arch}, controls, vix::engine::SanitizerMode::Thread).find("ThreadSanitizer") != std::string::npos,
        "32-bit Android ThreadSanitizer was admitted");
  require(n::gnu_native_target_capability_issue({O::windows, A::aarch64}, controls, vix::engine::SanitizerMode::Address).find("x86") != std::string::npos,
      "MSVC AddressSanitizer was admitted for an unsupported ARM64 runtime");
  n::NativeToolchainIdentity android;
  android.compilerFamily = "clang"; android.compilerTarget = "aarch64-linux-android24";
  require(n::native_toolchain_instrumentation_issue(android, vix::engine::SanitizerMode::Address).find("sysroot") != std::string::npos,
      "Android instrumentation inferred a runtime from compiler naming alone");
  android.observedSysroot = "/declared-observation"; android.resolvedSysroot = "/resolved-observation";
  require(n::native_toolchain_instrumentation_issue(android, vix::engine::SanitizerMode::Thread).empty(),
      "compatible observed Android sanitizer facts were rejected by pure admission");
  android.compilerTarget = "aarch64-linux-android21";
  require(n::native_toolchain_instrumentation_issue(android, vix::engine::SanitizerMode::Thread).find("API 24") != std::string::npos,
      "Android TSan was admitted with missing target libc API symbols");
  controls.linkerArguments = {"-lm"};
  require(n::gnu_native_target_capability_issue(linux64, controls, vix::engine::SanitizerMode::None).find("linker arguments") != std::string::npos,
      "target admission ignored an incompatible stage request");
  controls.linkerArguments.clear();
  require(!n::gnu_native_target_capability_issue({}, controls, vix::engine::SanitizerMode::None).empty(), "unknown target facts were guessed");
  require(!n::gnu_native_target_capability_issue({static_cast<O>(999), A::x86_64}, controls, vix::engine::SanitizerMode::None).empty(),
      "invalid typed operating-system facts were accepted");
  require(!n::gnu_native_target_capability_issue({O::linux_, static_cast<A>(999)}, controls, vix::engine::SanitizerMode::None).empty(),
      "invalid typed architecture facts were accepted");
  require(!n::gnu_native_target_capability_issue(linux64, controls, static_cast<vix::engine::SanitizerMode>(999)).empty(),
      "invalid typed diagnostic mode was accepted");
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
