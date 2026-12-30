#include "../src/MsvcNativeLinkInputs.hpp"
#include "../src/CompilerToolQueryDirectory.hpp"
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <atomic>
#include <algorithm>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace d = n::detail;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
  std::string text(const fs::path &path) { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
  void number(std::string &bytes, std::size_t offset, std::uint32_t value, unsigned width)
  { for (unsigned index = 0; index < width; ++index) bytes.at(offset + index) = static_cast<char>((value >> (index * 8)) & 255u); }
  std::string object(std::string_view directives, std::uint32_t machine = 0x8664)
  {
    std::string bytes(60, '\0'); number(bytes, 0, machine, 2); number(bytes, 2, 1, 2);
    bytes.replace(20, 8, ".drectve"); number(bytes, 36, static_cast<std::uint32_t>(directives.size()), 4);
    number(bytes, 40, 60, 4); bytes += directives; return bytes;
  }
  std::string archive(std::string_view directives)
  {
    const auto payload = object(directives); std::string header(60, ' ');
    header.replace(0, 9, "member.o/"); const auto size = std::to_string(payload.size()); header.replace(48, size.size(), size);
    header.replace(58, 2, "`\n"); header += payload; if (payload.size() % 2) header += '\n';
    return "!<arch>\n" + header;
  }
  void write(const fs::path &path, std::string_view value)
  {
    std::ofstream stream(path, std::ios::binary); stream.write(value.data(), static_cast<std::streamsize>(value.size())); stream.close();
    require(stream.good(), "cannot write owned MSVC link input fixture");
  }
  n::NativeBuildInputSnapshot snapshot(const d::MsvcNativeLinkInputs &inputs)
  {
    n::NativeBuildInputSnapshot value;
    value.configurationInputs = inputs.files;
    value.toolFileObservations = std::make_shared<const std::map<fs::path, std::string>>(inputs.observations);
    return value;
  }
}
int main()
{
  try
  {
    d::CompilerToolQueryDirectory temporary; require(!temporary.path.empty(), "cannot claim isolated link input fixture");
    const auto owner = temporary.path / "project", first = temporary.path / fs::path{u8"SDK first \u03bb"}, second = temporary.path / "SDK second";
    fs::create_directory(owner); fs::create_directory(first); fs::create_directory(second);
    const auto source = owner / "input.obj", runtime = second / "runtime.lib", base = first / "base.lib";
    const auto a = archive("/DEFAULTLIB:base.lib /FAILIFMISMATCH:revision=41"), b = archive("/DEFAULTLIB:base.lib /FAILIFMISMATCH:revision=42");
    write(source, object("/DEFAULTLIB:runtime /DEFAULTLIB:optional /DEFAULTLIB:runtime.lib"));
    write(runtime, a); write(base, archive("/DEFAULTLIB:runtime.lib"));
    write(second / "unrelated.lib", "unreferenced invalid library must never be scanned");
    n::NativeToolchainEnvironment environment;
    environment.variables = {{"LIB", '"' + text(first) + "\";\"" + text(second) + '"'}, {"LINK", "/WX:NO"}, {"_LINK_", "/OPT:REF"}};
    const auto platform = n::native_source_platform_from_compiler_target("x86_64-pc-windows-msvc");
    const auto observe = [&](const std::vector<std::string> &options = {}, const vix::engine::process::ObservationOptions *control = nullptr) {
      vix::engine::InputFingerprintSession files;
      return d::observe_msvc_native_link_inputs({source}, owner, platform, options, files, &environment, control);
    };
    const auto initial = observe();
    if (!initial.valid()) std::cerr << initial.issue << '\n';
    require(initial.valid() && initial.files.size() == 2 && initial.files[0].path == runtime && initial.files[1].path == base &&
        initial.potentiallyMissingLibraries == std::vector<std::string>{"optional"},
        "ordered LIB lookup, transitive default libraries, cycles or potentially unselected missing references were lost");
    require(initial.operandContents.at(source) == vix::engine::sha256_hex(object("/DEFAULTLIB:runtime /DEFAULTLIB:optional /DEFAULTLIB:runtime.lib")) &&
        !initial.hasPotentialExports && initial.files[0].maximumBytes.has_value(), "caller operand content or bounded runtime read contract was omitted");
    std::string issue;
    require(n::native_input_snapshot_matches(snapshot(initial), issue), "observed link inputs cannot use Engine's existing snapshot validation");
    const auto warm = observe();
    require(warm.valid() && warm.identity == initial.identity, "unchanged MSVC link closure changed its content identity");
    const auto modified = fs::last_write_time(runtime);
    write(runtime, b); fs::last_write_time(runtime, modified);
    require(!n::native_input_snapshot_matches(snapshot(initial), issue), "restored timestamp hid runtime library byte mutation");
    const auto changed = observe(); require(changed.valid() && changed.identity != initial.identity, "changed runtime archive reused an old link identity");
    write(runtime, a); fs::last_write_time(runtime, modified);
    const auto restored = observe(); require(restored.valid() && restored.identity == initial.identity, "runtime A-to-B-to-A content identity failed to recover");
    const auto priorSearch = snapshot(restored);
    write(first / "runtime.lib", a);
    require(!n::native_input_snapshot_matches(priorSearch, issue), "earlier LIB provider appeared without invalidating namespace observations");
    const auto shadowed = observe();
    require(shadowed.valid() && shadowed.files.front().path == first / "runtime.lib" && shadowed.identity != initial.identity,
        "ordered LIB lookup continued to use a shadowed SDK provider");
    write(first / "runtime.lib", "corrupt");
    require(!observe().valid(), "corrupt selected archive silently fell back to a later SDK library");
    fs::remove(first / "runtime.lib");
    const auto noDefaults = observe({"/NODEFAULTLIB"});
    require(noDefaults.valid() && noDefaults.files.empty() && noDefaults.potentiallyMissingLibraries.empty(),
        "unconditional NODEFAULTLIB still observed unused SDK runtime libraries");
    environment.variables[1].second = "/NODEFAULTLIB";
    require(observe().files.empty() && observe().valid(), "inherited LINK NODEFAULTLIB did not control runtime observation");
    environment.variables[1].second = "/WX:NO"; environment.variables[2].second = "/NODEFAULTLIB";
    require(observe().files.empty() && observe().valid(), "appended LINK NODEFAULTLIB did not control runtime observation");
    environment.variables[2].second = "/OPT:REF";
    environment.variables.emplace_back("LIBPATH", text(first / "unrelated metadata"));
    require(observe().identity == initial.identity, "metadata-only LIBPATH introduced a native library provider");
    environment.variables.back() = {"_LINK_", "/OUT:escaped.exe"};
    require(!observe().valid(), "duplicate/unsafe inherited link environment was accepted");
    environment.variables.pop_back();
    std::atomic<bool> stopped{true}; vix::engine::process::ObservationOptions cancelled; cancelled.stopRequested = &stopped;
    require(observe({}, &cancelled).issue.find("interrupted") != std::string::npos, "cancelled runtime observation proceeded to read inputs");
    cancelled.stopRequested = nullptr; cancelled.timeout = std::chrono::milliseconds{-1};
    require(!observe({}, &cancelled).valid(), "negative runtime observation timeout was accepted");
    write(source, object("/OUT:escaped.exe"));
    require(observe().issue.find("directive") != std::string::npos && !observe({"/NODEFAULTLIB"}).valid(),
        "object-embedded output controls bypassed native input/publication admission");
    write(source, object("", 0x14c));
    require(observe().issue.find("architecture") != std::string::npos, "wrong-architecture object was admitted before linking");
    write(source, object("/DEFAULTLIB:runtime.lib"));
    const auto expected = observe().identity;
    const auto run = [&] { return observe().identity; };
    auto left = std::async(std::launch::async, run), right = std::async(std::launch::async, run);
    require(!expected.empty() && left.get() == expected && right.get() == expected, "independent runtime observation sessions shared mutable state");
#ifndef _WIN32
    const auto alias = owner / "object alias.obj";
    fs::create_symlink(source.filename(), alias);
    vix::engine::InputFingerprintSession aliasFiles;
    const auto aliases = d::observe_msvc_native_link_inputs({alias, source}, owner, platform, {}, aliasFiles, &environment);
    require(aliases.valid() && aliases.operandContents.size() == 2 && aliases.operandContents.at(alias) == aliases.operandContents.at(source),
        "two logical object locators lost a declared input when resolving to one file");
#endif
    const auto beforeUnrelated = observe(); write(second / "another unrelated.lib", "not a referenced provider");
    require(observe().identity == beforeUnrelated.identity, "unrelated SDK entries changed the selected library content identity");
    {
      write(source, object("/INFERASANLIBS"));
      require(observe({"/INFERASANLIBS:NO"}).issue.find("sanitizer runtime inference") != std::string::npos,
          "object-embedded sanitizer inference bypassed the selected native link policy");
      write(source, object("/DEFAULTLIB:runtime.lib"));
      require(observe({"/INFERASANLIBS"}).issue.find("AddressSanitizer runtime library") != std::string::npos,
          "ASan inference was admitted without an installed runtime family");
      for (const auto index : {1u, 2u})
      {
        const auto saved = environment.variables[index].second;
        environment.variables[index].second = "/INFERASANLIBS";
        require(observe({"/INFERASANLIBS:NO"}).issue.starts_with(environment.variables[index].first + ":"),
            "inherited linker environment contradicted the native sanitizer policy");
        environment.variables[index].second = saved;
      }
      write(first / "clang_rt.asan_dynamic-x86_64.lib", archive(""));
      write(first / "clang_rt.asan_dynamic_runtime_thunk-x86_64.lib", archive(""));
      require(observe({"/INFERASANLIBS"}).issue.find("runtime DLL") != std::string::npos,
          "ASan import libraries were mistaken for an available dynamic runtime");
      // A bounded PE metadata fixture exercises file admission, not execution.
      std::string dll(256, '\0'); dll[0] = 'M'; dll[1] = 'Z'; number(dll, 60, 64, 4);
      dll.replace(64, 4, "PE\0\0", 4); number(dll, 68, 0x8664, 2); number(dll, 84, 112, 2); number(dll, 86, 0x2000, 2); number(dll, 88, 0x20b, 2);
      const auto runtimeDll = first / "clang_rt.asan_dynamic-x86_64.dll"; write(runtimeDll, dll);
      const auto sanitizer = observe({"/INFERASANLIBS"});
      require(sanitizer.valid() && std::any_of(sanitizer.files.begin(), sanitizer.files.end(), [&](const auto &file) { return file.path == runtimeDll; }),
          "available ASan DLL/library inputs were not retained");
      const auto timestamp = fs::last_write_time(runtimeDll); dll[240] = 1; write(runtimeDll, dll); fs::last_write_time(runtimeDll, timestamp);
      require(observe({"/INFERASANLIBS"}).identity != sanitizer.identity, "runtime DLL mutation with restored time reused ASan identity");
      dll[240] = 0; write(runtimeDll, dll); fs::last_write_time(runtimeDll, timestamp);
      require(observe({"/INFERASANLIBS"}).identity == sanitizer.identity, "ASan runtime A-to-B-to-A reuse lost its content identity");
      require(observe({"/INFERASANLIBS", "/INFERASANLIBS:NO"}).identity == observe().identity,
          "disabled ASan inference still depended on unconsumed runtime candidates");
      dll[69] = static_cast<char>(0xaa); write(runtimeDll, dll);
      require(observe({"/INFERASANLIBS"}).issue.find("target") != std::string::npos,
          "incompatible ASan runtime DLL architecture was admitted");
      fs::remove(runtimeDll); fs::remove(first / "clang_rt.asan_dynamic-x86_64.lib"); fs::remove(first / "clang_rt.asan_dynamic_runtime_thunk-x86_64.lib");
    }
    fs::remove(source);
    require(!observe().valid(), "missing primary object was accepted as an empty link closure");
    write(source, object("")); fs::resize_file(source, 256 * 1024 * 1024 + 1);
    require(observe().issue.find("byte budget") != std::string::npos, "excessive sparse object was read without enforcing the declared size limit");
    std::cout << checks << " MSVC input-closure fixture checks passed; no actual Windows SDK or linker was executed\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
