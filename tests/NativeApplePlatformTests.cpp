#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/Process.hpp>
#include "../src/NativeDriverLinkInputs.hpp"
#include <chrono>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string_view>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace
{
  void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix Apple platform " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated Apple platform fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void number(std::string &bytes, std::size_t offset, std::uint32_t value, bool little = true)
  {
    for (unsigned index = 0; index < 4; ++index)
      bytes.at(offset + index) = static_cast<char>((value >> (8 * (little ? index : 3 - index))) & 255);
  }
  std::string object(std::uint32_t platform, bool wide = true, bool little = true)
  {
    const auto header = wide ? 32u : 28u;
    std::string bytes(header + 24, '\0');
    number(bytes, 0, wide ? 0xfeedfacf : 0xfeedface, little);
    number(bytes, 4, wide ? 0x100000c : 12, little); number(bytes, 12, 1, little);
    number(bytes, 16, 1, little); number(bytes, 20, 24, little);
    number(bytes, header, 0x32, little); number(bytes, header + 4, 24, little);
    number(bytes, header + 8, platform, little); number(bytes, header + 12, 0x000d0201, little);
    number(bytes, header + 16, 0x000e0100, little);
    return bytes;
  }
  void write(const fs::path &path, std::string_view bytes)
  { std::ofstream output(path, std::ios::binary); output.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); require(output.good(), "cannot write Apple fixture"); }
  std::string member(std::string_view name, std::string_view payload)
  {
    std::string header(60, ' '); header.replace(0, name.size(), name);
    const auto size = std::to_string(payload.size()); header.replace(48, size.size(), size); header.replace(58, 2, "`\n");
    header.append(payload); if (payload.size() % 2) header.push_back('\n');
    return header;
  }
}
int main()
{
  try
  {
    using Flavor = n::detail::DarwinLinkerFlavor;
    const auto flavor = n::detail::darwin_linker_flavor_from_version;
    require(flavor("Ubuntu LLD 18.1.3\n") == Flavor::llvm && flavor("LLD 19.1.0\r\n") == Flavor::llvm &&
        flavor("@(#)PROGRAM:ld PROJECT:ld64-951.9\n") == Flavor::apple &&
        flavor("@(#)PROGRAM:ld PROJECT:ld-1167.5\n") == Flavor::apple,
        "recognized Darwin linker version evidence lost its search family");
    for (const auto &invalid : {std::string{}, std::string{"LLD unknown"}, std::string{"notLLD 18.0"},
        std::string{"@(#)PROGRAM:ld PROJECT:ld64-x"}, std::string{"LLD 18.0\n@(#)PROGRAM:ld PROJECT:ld64-951\n"},
        std::string{"LLD 18.0\x1b"}, std::string(4097, 'x')})
      require(!flavor(invalid), "malformed or contradictory Darwin linker version evidence was accepted");
    Root root;
    const auto file = root.path / "input.o";
    write(file, object(2));
    const auto ios = n::inspect_native_artifact(file);
    require(ios.valid(), "valid iOS format metadata was not recognized");
    const auto issue = n::native_artifact_target_issue(ios,
        {n::NativeOperatingSystem::macos, n::NativeArchitecture::aarch64});
    require(issue.find("platform") != std::string::npos,
            "iOS Mach-O was admitted as a macOS object of the same architecture");
    const auto inspect = [&](const std::string &bytes) { write(file, bytes); return n::inspect_native_artifact(file); };
    for (const bool wide : {false, true})
      for (const bool little : {false, true})
      {
        const auto value = inspect(object(1, wide, little));
        require(value.valid() && value.machines.size() == 1 && value.machines.front().appleBuildVersions ==
                std::vector<n::NativeAppleBuildVersion>{{1, 0x000d0201, 0x000e0100}},
                "Apple deployment facts lost their width or byte order");
      }
    const auto reference = [&](std::uint32_t kind, std::string_view name, bool wide = true, bool little = true) {
      auto bytes = object(1, wide, little);
      const auto prefix = (kind & 0x7fffffffu) == 0x1c ? 12u : 24u;
      const auto alignment = wide ? 8u : 4u;
      const auto length = (prefix + name.size() + 1 + alignment - 1) / alignment * alignment;
      std::string command(length, '\0');
      number(command, 0, kind, little); number(command, 4, static_cast<std::uint32_t>(length), little);
      number(command, 8, prefix, little); command.replace(prefix, name.size(), name);
      bytes += command; number(bytes, 16, 2, little); number(bytes, 20, static_cast<std::uint32_t>(24 + length), little);
      return bytes;
    };
    constexpr std::u8string_view utf8Name{u8"/SDK with spaces/\u00e9/libfixture.dylib"};
    const std::string libraryName{utf8Name.begin(), utf8Name.end()};
    for (const auto &[kind, expected] : std::vector<std::pair<std::uint32_t, n::NativeAppleLibraryKind>>{
        {0xdu, n::NativeAppleLibraryKind::identity}, {0xcu, n::NativeAppleLibraryKind::load},
        {0x80000018u, n::NativeAppleLibraryKind::weak}, {0x8000001fu, n::NativeAppleLibraryKind::reexport},
        {0x80000023u, n::NativeAppleLibraryKind::upward}, {0x20u, n::NativeAppleLibraryKind::lazy},
        {0x8000001cu, n::NativeAppleLibraryKind::rpath}})
      for (const bool wide : {false, true})
        for (const bool little : {false, true})
        {
          const auto value = inspect(reference(kind, libraryName, wide, little));
          require(value.valid() && value.machines.size() == 1 && value.machines.front().appleLibraries ==
              std::vector<n::NativeAppleLibraryReference>{{expected, libraryName}},
              "Mach-O loader references lost their kind, bytes or byte order");
        }
    for (const auto &name : {std::string{}, std::string(4097, 'x'), std::string{"bad\npath"}, std::string{"bad\x1bpath"}})
      require(!inspect(reference(0x8000001fu, name)).valid(), "invalid Mach-O loader string was accepted");
    auto unterminated = reference(0x8000001fu, "fixture");
    unterminated.replace(80, unterminated.size() - 80, unterminated.size() - 80, 'x');
    require(inspect(unterminated).issue.find("unterminated") != std::string::npos, "unterminated Mach-O dependency path was accepted");
    auto badOffset = reference(0x8000001fu, "fixture"); number(badOffset, 64, 8);
    require(inspect(badOffset).issue.find("offset") != std::string::npos, "Mach-O loader name offset entered the command header");
    const auto referenceArchive = inspect("!<arch>\n" + member("first.o/", reference(0x8000001fu, "/usr/lib/first.dylib")) +
        member("second.o/", reference(0x8000001fu, "/usr/lib/second.dylib")));
    require(referenceArchive.valid() && referenceArchive.machines.size() == 2,
        "machine aggregation discarded distinct loader dependency evidence");
    for (const auto command : {0x24u, 0x25u, 0x2fu, 0x30u})
    {
      auto bytes = object(1); bytes.resize(48);
      number(bytes, 20, 16); number(bytes, 32, command); number(bytes, 36, 16);
      number(bytes, 40, 0x000a0f00); number(bytes, 44, 0);
      const auto value = inspect(bytes);
      require(value.valid() && value.machines.front().appleBuildVersions.front().platform ==
          (command == 0x24 ? 1u : command == 0x25 ? 2u : command == 0x2f ? 3u : 4u),
          "legacy Apple deployment platform was not preserved");
      require(value.machines.front().appleBuildVersions.front().sdkVersion == 0,
          "an unavailable Apple SDK version was invented");
    }
    const auto mixedArchive = inspect("!<arch>\n" + member("mac.o/", object(1)) + member("ios.o/", object(2)));
    require(mixedArchive.valid() && mixedArchive.machines.size() == 2 &&
        !n::native_artifact_target_issue(mixedArchive, {n::NativeOperatingSystem::macos, n::NativeArchitecture::aarch64}, true).empty(),
        "archive aggregation lost a conflicting platform of the same machine architecture");
    auto otherSlice = object(2); number(otherSlice, 4, 0x1000007);
    std::string universal(48, '\0'); number(universal, 0, 0xcafebabe, false); number(universal, 4, 2, false);
    number(universal, 8, 0x100000c, false); number(universal, 16, 48, false); number(universal, 20, 56, false);
    number(universal, 28, 0x1000007, false); number(universal, 36, 104, false); number(universal, 40, 56, false);
    universal += object(1) + otherSlice;
    const auto slices = inspect(universal);
    require(slices.valid() && slices.universal &&
        n::native_artifact_target_issue(slices, {n::NativeOperatingSystem::macos, n::NativeArchitecture::aarch64}).empty() &&
        !n::native_artifact_target_issue(slices, {n::NativeOperatingSystem::macos, n::NativeArchitecture::x86_64}).empty(),
        "Apple platform metadata was lost or shared across universal architecture slices");
    auto simulator = object(1); simulator += object(7).substr(32);
    number(simulator, 16, 2); number(simulator, 20, 48);
    require(inspect(simulator).issue.find("multiple platforms") != std::string::npos,
        "multiple Apple platforms were certified without simulator support");
    number(simulator, 24, 0x08000000);
    const auto compatible = inspect(simulator);
    require(compatible.valid() && compatible.machines.front().appleBuildVersions.size() == 2 &&
        n::native_artifact_target_issue(compatible, {n::NativeOperatingSystem::macos, n::NativeArchitecture::aarch64}).empty(),
        "legitimate Mach-O simulator-support metadata was rejected");
    number(simulator, 64, 2);
    require(inspect(simulator).issue.find("simulator-support platform") != std::string::npos,
        "device iOS platform was accepted in the macOS simulator-support set");
    auto duplicate = object(1); duplicate += object(1).substr(32);
    number(duplicate, 16, 2); number(duplicate, 20, 48); number(duplicate, 68, 0x000c0000);
    require(inspect(duplicate).issue.find("conflicting platform") != std::string::npos,
        "conflicting deployment versions for one platform were accepted");
    for (const auto &bad : std::vector<std::pair<unsigned, std::uint32_t>>{
        {16, 65537}, {16, 0}, {20, 25}, {36, 0}, {36, 20}, {36, 64}, {52, 1}})
    {
      auto malformed = object(1); number(malformed, bad.first, bad.second);
      require(!inspect(malformed).valid(), "malformed Mach-O load command metadata was accepted");
    }
    auto truncated = object(1); truncated.pop_back();
    require(!inspect(truncated).valid(), "truncated Mach-O command payload was accepted");
    std::string variants{"!<arch>\n"};
    for (unsigned index = 0; index != 257; ++index)
    { auto bytes = object(1); number(bytes, 44, 0x000d0000 + index); variants += member("version.o/", bytes); }
    require(inspect(variants).issue.find("machine-variant") != std::string::npos,
        "distinct deployment variants exceeded the bounded inspection result");
#ifdef VIX_ENGINE_TEST_APPLE_CLANG
    const auto source = root.path / "source.c";
    write(source, "int value(void){return 41;}\n");
    for (const auto &[triple, allowed] : std::vector<std::pair<std::string, bool>>{
        {"arm64-apple-macosx11.0", true}, {"arm64-apple-ios14.0", false}, {"arm64-apple-ios14.0-simulator", false}})
    {
      vix::engine::process::Command compile;
      compile.argv = {VIX_ENGINE_TEST_APPLE_CLANG, "--target=" + triple, "-x", "c", "-c", source.string(), "-o", file.string()};
      const auto built = vix::engine::process::execute(compile);
      if (!built.success()) std::fprintf(stderr, "%s\n", built.output.c_str());
      require(built.success(), "installed Clang failed to produce its Apple target fixture");
      const auto artifact = n::inspect_native_artifact(file);
      require(artifact.valid() && !artifact.machines.front().appleBuildVersions.empty(), "actual Clang Apple deployment facts were lost");
      require(n::native_artifact_target_issue(artifact, {n::NativeOperatingSystem::macos, n::NativeArchitecture::aarch64}).empty() == allowed,
          "actual Clang Apple platform was incorrectly admitted");
      std::printf("PASS Clang Apple object %s; inspected without target execution\n", triple.c_str());
    }
#else
    std::puts("NOT RUN real Apple cross objects: no configured Clang");
#endif
    std::puts("Apple Mach-O platforms, deployment facts, archives, malformed metadata and limits passed");
  }
  catch (const std::exception &error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
