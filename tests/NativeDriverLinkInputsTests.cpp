#include "../src/NativeDriverLinkInputs.hpp"
#include "EnvGuard.hpp"
#include <vix/engine/ExecutableLookup.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace vix::engine;
namespace n = vix::engine::native;
namespace d = n::detail;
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
        const auto candidate = fs::temp_directory_path() / ("vix driver inputs " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim driver input fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &path, std::string_view bytes)
  { std::ofstream output(path, std::ios::binary); output << bytes; require(output.good(), "cannot write driver input fixture"); }
  std::string read(const fs::path &path)
  { std::ifstream input(path, std::ios::binary); return {std::istreambuf_iterator<char>{input}, {}}; }
  std::string quote(std::string_view value)
  {
    std::string result{"\""}; for (const char c : value) { if (c == '\\' || c == '"') result.push_back('\\'); result.push_back(c); }
    return result + '"';
  }
}
int main(int argc, char **argv)
{
  if (argc > 1 && std::string_view{argv[1]} == "-###")
  {
    std::string output, object;
    for (int index = 2; index < argc; ++index)
    {
      if (std::string_view{argv[index]} == "-o" && index + 1 < argc) output = argv[++index];
      else if (fs::path{argv[index]}.extension() == ".o") object = argv[index];
    }
    std::cerr << " " << quote(argv[0]) << " \"-o\" " << quote(output) << ' ' << quote(object) << ' ' << read("driver-evidence") << '\n';
    return 0;
  }
  try
  {
    Root root; fs::create_directory(root.path / "libraries");
    const auto self = resolve_executable_on_path(argv[0]); require(self.has_value(), "cannot locate driver fixture executable");
    const auto source = root.path / "runtime.c", machine = root.path / "runtime.o";
    write(source, "int runtime_value(void){return 41;}\n");
    process::Command compile; compile.argv = {VIX_ENGINE_TEST_COMPILER, "-x", "c", "-c", source.string(), "-o", machine.string()};
    require(process::execute(compile).success(), "cannot compile real runtime machine fixture");
    fs::copy_file(machine, root.path / "libraries/libactual.so");
    const auto script = root.path / "libraries/libscript.so";
    write(script, "/* bounded script */ INPUT(AS_NEEDED(-lactual))");
    const auto evidence = root.path / "driver-evidence";
    const auto libraryRoot = quote("-L" + (root.path / "libraries").string());
    write(evidence, libraryRoot + " -lscript -lscript");
    const std::vector<std::string> command{self->string(), (root.path / "planned object.o").string(), "-o", (root.path / "final").string()};
    const auto collect = [&](const n::NativeSourcePlatform &platform) {
      InputFingerprintSession fingerprints;
      return d::observe_native_driver_link_inputs(command, {root.path / "planned object.o"}, root.path, platform, fingerprints, nullptr, nullptr);
    };
    const auto platform = n::native_host_source_platform();
    const auto first = collect(platform); require(first.valid() && first.files.size() == 2 && !first.observations.empty(),
        first.issue.empty() ? "runtime script closure lost files, bounds or deduplication" : first.issue.c_str());
    require(!fs::exists(root.path / "final") && !fs::exists(root.path / "planned object.o"), "runtime query wrote a published path");
    const auto same = collect(platform); require(same.valid() && same.identity == first.identity, "unchanged runtime closure is unstable");
    auto left = std::async(std::launch::async, [&] { return collect(platform); });
    auto right = std::async(std::launch::async, [&] { return collect(platform); });
    require(left.get().identity == first.identity && right.get().identity == first.identity, "concurrent runtime observations shared mutable state");
    n::NativeBuildPlan saved;
    saved.compilerObservations = std::make_shared<const std::map<fs::path, std::string>>(first.observations);
    std::string diagnostic;
    require(n::native_plan_configuration_matches(saved, diagnostic), "new runtime observation did not satisfy the pre-execution gate");
    const auto previousTime = fs::last_write_time(script);
    write(script, "/* changed script */ INPUT(AS_NEEDED(-lactual))"); fs::last_write_time(script, previousTime);
    const auto changed = collect(platform); require(changed.valid() && changed.identity != first.identity, "runtime content change with restored date did not change identity");
    require(!n::native_plan_configuration_matches(saved, diagnostic) && diagnostic.find("changed after observation") != std::string::npos,
        "a runtime changed after planning passed the existing execution/publication observation gate");
    write(script, "OUTPUT_FORMAT(elf64-x86-64) GROUP(libactual.so)");
    require(collect(platform).valid(), "bounded format declaration or script-relative runtime input was lost");
    write(script, "OUTPUT_FORMAT(elf64-x86-64,elf64-little,elf64-big) INPUT(libactual.so)");
    require(collect(platform).valid(), "three-format GNU script declaration was rejected");
    write(script, "OUTPUT_FORMAT(elf64-x86-64,) INPUT(libactual.so)");
    require(!collect(platform).valid(), "malformed output format was accepted");
    write(evidence, libraryRoot + " " + quote("--sysroot=" + root.path.string()) + " -lscript");
    write(script, "INPUT(/runtime.o)");
    require(collect(platform).valid(), "absolute script input was not bound to the declared sysroot");
    write(script, "INPUT(=/runtime.o $SYSROOT/runtime.o)");
    require(collect(platform).valid(), "explicit script sysroot prefixes were not resolved");
    write(evidence, libraryRoot + " -lscript -lscript");
    write(script, std::string(16385, ' ')); require(!collect(platform).valid(), "oversized unknown runtime script was accepted");
    write(script, "INPUT(-lscript)"); require(!collect(platform).valid(), "recursive runtime script was accepted");
    write(script, "SEARCH_DIR(/host) INPUT(-lactual)"); require(!collect(platform).valid(), "untracked script search state was accepted");
    write(script, "INPUT(-lactual"); require(!collect(platform).valid(), "incomplete runtime script was accepted");
    write(script, "INPUT(-lmissing)"); const auto missing = collect(platform);
    require(!missing.valid() && missing.issue.find("missing") != std::string::npos, "missing runtime library was not diagnosed");
    write(evidence, libraryRoot + " --pop-state -lactual"); require(!collect(platform).valid(), "unbalanced linker state was accepted");
    write(evidence, libraryRoot + " --push-state -Bstatic -lactual --pop-state"); require(!collect(platform).valid(), "static lookup reused a dynamic library");
    process::Command archive; archive.argv = {VIX_ENGINE_TEST_ARCHIVER, "rcs", (root.path / "libraries/libactual.a").string(), machine.string()};
    require(process::execute(archive).success(), "cannot produce real runtime archive fixture");
    require(collect(platform).valid(), "static library lookup did not honor selected linker state");
    write(evidence, libraryRoot + " -l:libactual.so"); require(collect(platform).valid(), "exact-name runtime lookup was lost");
    auto foreign = platform; foreign.architecture = platform.architecture == n::NativeArchitecture::aarch64 ? n::NativeArchitecture::x86_64 : n::NativeArchitecture::aarch64;
    const auto mismatch = collect(foreign); require(!mismatch.valid() && mismatch.issue.find("incompatible") != std::string::npos,
        "runtime with a contradictory machine architecture was accepted");
    // wasm-ld's -l lookup uses archives, even when an ELF .so is present in
    // the same directory. This is an admission fixture, not a WASI SDK.
    const auto wasm = root.path / "memory.o";
    write(wasm, std::string{"\0asm\1\0\0\0\5\3\1\0\0", 13});
    archive.argv = {VIX_ENGINE_TEST_ARCHIVER, "rcs", (root.path / "libraries/libwasi.a").string(), wasm.string()};
    require(process::execute(archive).success(), "cannot produce WASI lookup fixture archive");
    fs::copy_file(machine, root.path / "libraries/libwasi.so");
    write(evidence, libraryRoot + " -lwasi");
    const n::NativeSourcePlatform wasi{n::NativeOperatingSystem::wasi, n::NativeArchitecture::wasm32};
    const auto wasiInputs = collect(wasi);
    require(wasiInputs.valid() && wasiInputs.files.size() == 1 && wasiInputs.files.front().path.filename() == "libwasi.a",
        "WASI runtime lookup selected an ELF dynamic library instead of its archive");
    write(root.path / "libraries/libwasi.a", "INPUT(-lactual)");
    const auto invalidWasi = collect(wasi);
    require(!invalidWasi.valid() && invalidWasi.issue.find("WebAssembly object or archive") != std::string::npos,
        "WASI runtime admission interpreted a GNU linker script");
    std::cout << "driver-selected runtime closure: content, lookup state, scripts, failures, ownership and machine admission passed\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
