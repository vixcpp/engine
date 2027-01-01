#include <vix/engine/NativeRuntime.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ArtifactPublication.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
  std::string text(const fs::path &path) { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }
  void number(std::string &bytes, std::size_t offset, std::uint32_t value, unsigned count)
  { for (unsigned index = 0; index < count; ++index) bytes.at(offset + index) = static_cast<char>((value >> (index * 8)) & 255u); }
  std::string macho(std::uint32_t kind, bool identity)
  {
    std::string bytes(32, '\0'); number(bytes, 0, 0xfeedfacfu, 4); number(bytes, 4, 0x0100000cu, 4); number(bytes, 12, kind, 4);
    unsigned commands = 0;
    const auto append = [&](std::uint32_t command, std::string_view name, bool path) {
      const std::size_t header = path ? 12 : 24;
      const auto count = (header + name.size() + 1 + 7) & ~std::size_t{7};
      std::string item(count, '\0'); number(item, 0, command, 4); number(item, 4, static_cast<std::uint32_t>(count), 4);
      number(item, 8, static_cast<std::uint32_t>(header), 4); item.replace(header, name.size(), name); bytes += item; ++commands;
    };
    if (identity) append(0xdu, "@rpath/provider.dylib", false);
    append(0xcu, "/usr/lib/libSystem.B.dylib", false);
    append(0x80000018u, "@rpath/optional.dylib", false); append(0x8000001cu, "@loader_path", true);
    number(bytes, 16, commands, 4); number(bytes, 20, static_cast<std::uint32_t>(bytes.size() - 32), 4); return bytes;
  }
}
int main()
{
  try
  {
    n::detail::CompilerToolQueryDirectory temporary; require(!temporary.path.empty(), "cannot claim isolated runtime fixture");
    const auto root = fs::absolute(temporary.path);
    const std::vector<fs::path> directories{root / fs::path{u8"first space \u00e9"}, root / "second", root / fs::path{u8"first space \u00e9"}};
    std::string issue;
    n::NativeRuntimeInfo elfPaths; elfPaths.searchPaths = {"$ORIGIN/bundle:$ORIGIN"};
    require(n::native_runtime_has_search_path(elfPaths, {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64}, "$ORIGIN") &&
        !n::native_runtime_has_search_path(elfPaths, {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64}, "$ORIGIN/not-listed"),
        "native runtime adaptation lost existing ELF path-list membership semantics");
    for (const auto platform : {n::NativeOperatingSystem::linux_, n::NativeOperatingSystem::android, n::NativeOperatingSystem::macos, n::NativeOperatingSystem::windows})
    {
      const bool windows = platform == n::NativeOperatingSystem::windows; const char separator = windows ? ';' : ':';
      const std::string expected = text(directories[0]) + separator + text(directories[1]);
      auto value = n::native_runtime_search_path(platform, directories, std::nullopt, issue);
      require(value && issue.empty() && value->second == expected && value->first ==
          (windows ? "PATH" : platform == n::NativeOperatingSystem::macos ? "DYLD_LIBRARY_PATH" : "LD_LIBRARY_PATH"),
          "runtime path lost platform, directory order, UTF-8, or introduced a current-directory component");
      const auto empty = n::native_runtime_search_path(platform, directories, "", issue);
      require(empty && empty->second == expected, "empty inherited runtime list introduced a current-directory component");
      const auto prepend = n::native_runtime_search_path(platform, directories, "existing", issue);
      require(prepend && prepend->second == expected + separator + "existing", "runtime prepend policy did not preserve the existing list");
      const auto append = n::native_runtime_search_path(platform, directories, "existing", issue, n::NativeRuntimeSearchOrder::append);
      require(append && append->second == std::string{"existing"} + separator + expected, "runtime append policy changed the legacy order");
      const auto unsafe = root / (windows ? "bad;name" : "bad:name");
      require(!n::native_runtime_search_path(platform, std::vector<fs::path>{unsafe}, {}, issue) && issue.find("represented") != issue.npos,
          "unrepresentable directory became multiple loader search entries");
    }
    n::NativeToolchainEnvironment selectedTools{{{"Path", "selected developer tools"}, {"INCLUDE", "compiler-only headers"}}};
    vix::engine::process::Command program;
    program.environment = {{"APP_ONLY", "preserved"}}; program.inheritEnvironment = true;
    require(n::prepare_native_tool_runtime_environment(program, n::NativeOperatingSystem::windows, selectedTools, issue) &&
        program.inheritEnvironment && program.environment == std::vector<std::pair<std::string,std::string>>{
            {"APP_ONLY", "preserved"}, {"PATH", "selected developer tools"}},
        "selected developer runtime discarded application inheritance or copied compiler-only settings");
    program.environment = {{"pAtH", "explicit application path"}}; program.inheritEnvironment = false;
    require(n::prepare_native_tool_runtime_environment(program, n::NativeOperatingSystem::windows, selectedTools, issue) &&
        !program.inheritEnvironment && program.environment.size() == 1 && program.environment.front().second == "explicit application path",
        "explicit application runtime override or closed policy was changed");
    const auto prior = program.environment;
    require(n::prepare_native_tool_runtime_environment(program, n::NativeOperatingSystem::linux_, selectedTools, issue) &&
        program.environment == prior, "Windows developer paths changed another host's runtime environment");
    selectedTools.variables.emplace_back("BAD", std::string{"bad\0value", 9});
    require(!n::prepare_native_tool_runtime_environment(program, n::NativeOperatingSystem::windows, selectedTools, issue) &&
        program.environment == prior, "invalid developer data mutated a program environment");
    vix::engine::process::Command command;
    command.argv = {"unused"}; command.inheritEnvironment = false;
    command.environment = {{"UNCHANGED", "value"}, {"LD_LIBRARY_PATH", "explicit"}};
    require(n::prepare_native_runtime_environment(command, n::NativeOperatingSystem::linux_, directories, issue) &&
        command.environment.size() == 2 && command.environment[0].second == "value" &&
        command.environment[1].second == text(directories[0]) + ":" + text(directories[1]) + ":explicit" &&
        !command.inheritEnvironment && command.argv.front() == "unused", "child loader context lost explicit overrides or closed policy");
    command.environment = {{"UNCHANGED", "value"}};
    require(n::prepare_native_runtime_environment(command, n::NativeOperatingSystem::linux_, directories, issue) &&
        command.environment.back().second == text(directories[0]) + ":" + text(directories[1]),
        "closed loader context inherited the parent search path");
    const auto preserved = command.environment;
    require(!n::prepare_native_runtime_environment(command, n::NativeOperatingSystem::wasi, directories, issue) &&
        command.environment == preserved, "failed loader composition mutated the child command");
    require(!n::prepare_native_runtime_environment(command, std::nullopt, directories, issue) &&
        command.environment == preserved, "unknown host became an invented loader platform");
    command.environment = {{"DUPLICATE", "a"}, {"DUPLICATE", "b"}};
    require(!n::prepare_native_runtime_environment(command, n::NativeOperatingSystem::linux_, directories, issue) &&
        issue.find("duplicate") != issue.npos, "invalid child environment escaped loader admission");
    require(!fs::exists(directories[0]), "pure runtime path composition accessed or prepared source directories");
    require(!n::native_runtime_search_path(n::NativeOperatingSystem::wasi, directories, {}, issue) && issue.find("platform") != issue.npos,
        "WASI acquired an invented dynamic-loader environment");
    require(!n::native_runtime_search_path(n::NativeOperatingSystem::linux_, std::vector<fs::path>{"relative"}, {}, issue) && issue.find("absolute") != issue.npos,
        "relative runtime path silently changed ownership");
    require(!n::native_runtime_search_path(n::NativeOperatingSystem::linux_, std::vector<fs::path>(193, root), {}, issue) && issue.find("192") != issue.npos,
        "runtime directory budget was ignored");
    require(!n::native_runtime_search_path(n::NativeOperatingSystem::linux_, directories, std::string(32768, 'x'), issue) && issue.find("excessive") != issue.npos,
        "existing environment budget was ignored");
    require(!n::native_runtime_search_path(n::NativeOperatingSystem::linux_, directories, std::string_view{"bad\0path", 8}, issue),
        "NUL in a runtime path escaped validation");
    const auto unicode = root / fs::path{u8"publication space é"}; fs::create_directory(unicode);
    const auto source = unicode / fs::path{u8"source é.cpp"}, cached = unicode / "cached", output = unicode / fs::path{u8"output é.data"};
    { std::ofstream sourceFile(source); sourceFile << "source"; }
    { std::ofstream cacheFile(cached); cacheFile << "first"; }
    const auto firstPublication = vix::engine::publish_standalone_artifact(cached, source, output, nullptr,
        vix::engine::StandaloneArtifactMode::data);
    require(firstPublication.succeeded, "Unicode output ownership could not be published");
    { std::ofstream cacheFile(cached); cacheFile << "second"; }
    const auto nextPublication = vix::engine::publish_standalone_artifact(cached, source, output, nullptr,
        vix::engine::StandaloneArtifactMode::data);
    require(nextPublication.succeeded && !nextPublication.unchanged, "Unicode output receipt lost its owner during replacement");
    const auto file = root / "metadata.dylib";
    const auto inspect = [&](std::uint32_t kind, bool identity) {
      const auto bytes = macho(kind, identity); std::ofstream imageFile(file, std::ios::binary); imageFile << bytes; imageFile.close();
      require(imageFile.good(), "cannot write Mach-O runtime fixture");
      return n::inspect_native_runtime(file, {n::NativeOperatingSystem::macos, n::NativeArchitecture::aarch64}, issue);
    };
    const auto image = inspect(6, true);
    require(image && image->sharedLibrary && image->name == "@rpath/provider.dylib" &&
        image->dependencies == std::vector<std::string>{"/usr/lib/libSystem.B.dylib"} &&
        image->weakDependencies == std::vector<std::string>{"@rpath/optional.dylib"} && image->searchPaths == std::vector<std::string>{"@loader_path"},
        "normalized Mach-O runtime evidence lost loader, weak dependency, or search-path semantics");
    require(!inspect(2, true) && issue.find("executable") != issue.npos, "executable dylib identity was silently accepted");
    const auto executable = inspect(2, false);
    require(executable && !executable->sharedLibrary && !executable->name, "runtime image kind was invented from dependency commands");
    require(!inspect(1, false) && issue.find("image") != issue.npos, "object file became a runtime image");
    for (const auto *name : {"libc.musl-x86_64.so.1", "libc.musl-aarch64.so.1", "ld-musl-x86_64.so.1", "ld-musl-aarch64.so.1"})
      require(n::native_platform_runtime_name(name, {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64}),
          "known Linux musl runtime family was omitted from bounded runtime recognition");
    require(!n::native_platform_runtime_name("libc.musl-unrecognized.so.1", {n::NativeOperatingSystem::linux_, n::NativeArchitecture::x86_64}),
        "musl runtime recognition became an arbitrary provider-name wildcard");
    require(n::native_platform_runtime_name("KERNEL32.DLL", {n::NativeOperatingSystem::windows, n::NativeArchitecture::x86_64}) &&
        !n::native_platform_runtime_name("third-party.dll", {n::NativeOperatingSystem::windows, n::NativeArchitecture::x86_64}),
        "Windows platform runtime policy lost case semantics or admitted a third-party provider");
    require(!n::native_platform_runtime_name("libc.so", {n::NativeOperatingSystem::android, n::NativeArchitecture::aarch64}),
        "Android runtime availability was inferred without API-specific NDK evidence");
    std::cout << checks << " native runtime metadata/path checks passed; metadata fixtures are not platform execution\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
