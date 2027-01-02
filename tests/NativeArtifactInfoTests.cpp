#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ContentHash.hpp>
#include "EnvGuard.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <tuple>
#if defined(__linux__)
#include <sys/stat.h>
#endif

namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace
{
  unsigned checks = 0;
  void require(bool condition, const char *message)
  { ++checks; if (!condition) { std::cerr << message << '\n'; std::exit(1); } }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix machine formats " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot create isolated machine-format fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  void write(const fs::path &path, std::string_view bytes)
  { std::ofstream file(path, std::ios::binary); file.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); require(file.good(), "cannot write machine-format fixture"); }
  void number(std::string &bytes, std::size_t offset, std::uint64_t value, unsigned width, bool little = true)
  {
    for (unsigned index = 0; index < width; ++index)
      bytes.at(offset + index) = static_cast<char>((value >> (8 * (little ? index : width - index - 1))) & 255);
  }
  std::string elf(std::uint16_t machine, bool wide, bool little = true)
  {
    std::string bytes(wide ? 64 : 52, '\0'); bytes.replace(0, 4, "\x7f" "ELF");
    bytes[4] = wide ? 2 : 1; bytes[5] = little ? 1 : 2; bytes[6] = 1;
    number(bytes, 16, 1, 2, little); number(bytes, 18, machine, 2, little); return bytes;
  }
  std::string macho(std::uint32_t cpu)
  { std::string bytes(32, '\0'); number(bytes, 0, 0xfeedfacf, 4); number(bytes, 4, cpu, 4); number(bytes, 12, 1, 4); return bytes; }
  std::string archive_member(std::string_view name, std::string_view payload)
  {
    std::string header(60, ' '); header.replace(0, name.size(), name);
    const auto length = std::to_string(payload.size()); header.replace(48, length.size(), length); header.replace(58, 2, "`\n");
    header += payload; if (payload.size() & 1) header += '\n'; return header;
  }
  std::string short_import(std::uint16_t machine, std::string_view symbol, std::string_view library,
      std::uint16_t flags = 4, std::string_view exportAs = {})
  {
    std::string bytes(20, '\0'); number(bytes, 2, 0xffff, 2); number(bytes, 6, machine, 2);
    bytes.append(symbol); bytes.push_back('\0'); bytes.append(library); bytes.push_back('\0');
    if (!exportAs.empty()) { bytes.append(exportAs); bytes.push_back('\0'); }
    number(bytes, 12, bytes.size() - 20, 4); number(bytes, 18, flags, 2); return bytes;
  }
}
int main(int argc, char **argv)
{
#ifdef VIX_TEST_ARTIFACT_COMPILER
  if (argc > 1)
  {
    vix::engine::process::Command command; command.argv = {VIX_TEST_ARTIFACT_COMPILER};
    for (int index = 1; index < argc; ++index) command.argv.emplace_back(argv[index]);
    command.mergeStdErr = false;
    vix::engine::process::ObservationOptions options; options.retainedBytes = 1024 * 1024;
    const auto executed = vix::engine::process::observe(command, options);
    std::cout << executed.stdoutEvidence; std::cerr << executed.stderrEvidence;
    const bool complete = executed.started && executed.evidenceComplete && executed.captureComplete && executed.inputComplete &&
        !executed.interrupted && !executed.timedOut;
    const auto output = std::find(command.argv.begin(), command.argv.end(), "-o");
    if (complete && executed.exitCode == 0 && output != command.argv.end() && output + 1 != command.argv.end() &&
        std::find(command.argv.begin(), command.argv.end(), "-c") != command.argv.end() &&
        fs::exists(fs::absolute(argv[0]).parent_path() / "corrupt-machine"))
    {
      std::fstream object(*(output + 1), std::ios::binary | std::ios::in | std::ios::out); object.seekp(18);
#if defined(__aarch64__)
      object.put(static_cast<char>(62));
#else
      object.put(static_cast<char>(183));
#endif
      object.put('\0');
    }
    return complete ? executed.exitCode : 127;
  }
#else
  (void)argc; (void)argv;
#endif
  using A = n::NativeArchitecture; using O = n::NativeOperatingSystem; using F = n::NativeObjectFormat;
  Root root;
  require(!n::inspect_native_artifact(root.path).valid() && !n::inspect_native_artifact(root.path / "missing").valid(),
      "non-file inputs were admitted as machine artifacts");
#if defined(__linux__)
  const auto pipe = root.path / "not an artifact";
  require(::mkfifo(pipe.c_str(), 0600) == 0, "cannot create special-file admission fixture");
  require(!n::inspect_native_artifact(pipe).valid(), "artifact inspection opened a special file");
#endif
  const auto path = root.path / fs::path{u8"machine é file"};
  const auto inspect = [&](const std::string &bytes) { write(path, bytes); return n::inspect_native_artifact(path); };
  for (const auto &[machine, architecture, wide] : {std::tuple{3u, A::x86_32, false}, {62u, A::x86_64, true},
      {40u, A::arm32, false}, {183u, A::aarch64, true}, {243u, A::riscv64, true}})
  {
    for (const bool little : {false, true})
    {
      const auto info = inspect(elf(static_cast<std::uint16_t>(machine), wide, little));
      require(info.valid() && info.machineEvidenceComplete && info.machines.size() == 1 &&
          info.machines.front().architecture == architecture && info.machines.front().pointerBytes == (wide ? 8u : 4u), "ELF machine facts were decoded incorrectly");
      require(n::native_artifact_target_issue(info, {O::linux_, architecture}).empty(), "matching ELF target was rejected");
      require(!n::native_artifact_target_issue(info, {O::windows, architecture}).empty(), "ELF was accepted as COFF");
    }
  }
  auto contradictory = inspect(elf(62, false));
  require(n::native_artifact_target_issue(contradictory, {O::linux_, A::x86_64}).find("width") != std::string::npos, "ELF class did not constrain target machine width");
  for (const auto &[machine, architecture] : {std::pair{0x14cu, A::x86_32}, {0x8664u, A::x86_64}, {0xaa64u, A::aarch64}})
  {
    std::string bytes(60, '\0'); number(bytes, 0, machine, 2); number(bytes, 2, 1, 2);
    bytes.replace(20, 5, ".text");
    const auto info = inspect(bytes);
    require(info.valid() && info.machines.front().format == F::coff && info.machines.front().architecture == architecture, "COFF machine facts were lost");
    require(n::native_artifact_target_issue(info, {O::windows, architecture}).empty(), "matching COFF target was rejected");
    bytes = short_import(static_cast<std::uint16_t>(machine), "value", "provider.dll");
    const auto import = inspect(bytes);
    require(import.valid() && import.machines.front().architecture == architecture &&
        import.coffImportLibraries == std::vector<std::string>{"provider.dll"}, "COFF import member machine or DLL provenance was lost");
    const auto imported = inspect("!<arch>\n" + archive_member("provider.dll/", bytes));
    require(imported.valid() && n::native_artifact_target_issue(imported, {O::windows, architecture}).empty() &&
        n::native_artifact_target_issue(imported, {O::windows, architecture}, true).find("shared-library") != std::string::npos,
        "COFF import archive was mistaken for a self-contained static library");
    bytes.assign(56, '\0'); number(bytes, 2, 0xffff, 2); number(bytes, 6, machine, 2); number(bytes, 4, 2, 2);
    require(!inspect(bytes).valid(), "COFF bigobj classification ignored its format identifier");
    bytes.replace(12, 16, "\xc7\xa1\xba\xd1\xee\xba\xa9\x4b\xaf\x20\xfa\xf6\x6a\xa4\xdc\xb8", 16);
    require(inspect(bytes).machines.front().architecture == architecture, "COFF bigobj machine was lost");
  }
  for (unsigned nameType = 0; nameType <= 4; ++nameType)
    for (unsigned type = 0; type < 3; ++type)
      require(inspect(short_import(0x8664, "symbol", "provider.dll", static_cast<std::uint16_t>((nameType << 2) | type),
          nameType == 4 ? "exported_symbol" : "")).valid(), "supported COFF short import name/type was rejected");
  for (const unsigned flags : {3u, 20u, 32u, 65535u})
    require(!inspect(short_import(0x8664, "symbol", "provider.dll", static_cast<std::uint16_t>(flags))).valid(),
        "reserved COFF short import flags or missing export-as name were accepted");
  auto incompleteImport = short_import(0x8664, "symbol", "provider.dll");
  incompleteImport.pop_back(); require(!inspect(incompleteImport).valid(), "truncated COFF import strings were accepted");
  number(incompleteImport, 12, incompleteImport.size() - 20, 4);
  require(!inspect(incompleteImport).valid(), "unterminated COFF import name was accepted");
  require(!inspect(short_import(0x8664, "", "provider.dll")).valid() &&
      !inspect(short_import(0x8664, "symbol", "")).valid() &&
      !inspect(short_import(0x8664, std::string(4097, 's'), "provider.dll")).valid() &&
      !inspect(short_import(0x8664, "symbol", "provider.dll", 4, "extra")).valid(),
      "empty, oversized or excessive COFF import names were accepted");
  std::string importFlood{"!<arch>\n"};
  for (unsigned library = 0; library < 257; ++library)
    importFlood += archive_member("provider.dll/", short_import(0x8664, "symbol", "provider" + std::to_string(library) + ".dll"));
  require(inspect(importFlood).issue.find("256 DLL") != std::string::npos, "COFF DLL-name budget was not enforced");
  std::string pe(0x80 + 24 + 112, '\0'); pe[0] = 'M'; pe[1] = 'Z'; number(pe, 60, 0x80, 4);
  number(pe, 0x80, 0x4550, 4); number(pe, 0x84, 0x8664, 2); number(pe, 0x94, 112, 2); number(pe, 0x98, 0x20b, 2);
  auto image = inspect(pe);
  require(image.valid() && image.machines.front().format == F::pe && image.machines.front().architecture == A::x86_64, "PE image machine was lost");
  pe.resize(pe.size() - 1); require(!inspect(pe).valid(), "truncated PE optional header was accepted");
  number(pe, 60, 0xffffffff, 4); require(!inspect(pe).valid(), "unbounded PE offset was followed");
  const auto armMacho = macho(0x100000c); const auto x86Macho = macho(0x1000007);
  const auto mac = inspect(armMacho);
  require(mac.valid() && mac.machines.front().architecture == A::aarch64 && n::native_artifact_target_issue(mac, {O::macos, A::aarch64}).empty(), "Mach-O ARM64 was not recognized");
  std::string fat(48, '\0'); number(fat, 0, 0xcafebabe, 4, false); number(fat, 4, 2, 4, false);
  number(fat, 8, 0x100000c, 4, false); number(fat, 16, 48, 4, false); number(fat, 20, 32, 4, false);
  number(fat, 28, 0x1000007, 4, false); number(fat, 36, 80, 4, false); number(fat, 40, 32, 4, false);
  fat += armMacho + x86Macho;
  const auto universal = inspect(fat);
  require(universal.valid() && universal.universal && n::native_artifact_target_issue(universal, {O::macos, A::aarch64}).empty() &&
      n::native_artifact_target_issue(universal, {O::macos, A::x86_64}).empty(), "universal Mach-O target slice was not selected");
  require(!n::native_artifact_target_issue(universal, {O::macos, A::arm32}).empty(), "missing universal slice was invented");
  const auto armArchive = "!<arch>\n" + archive_member("arm.o/", armMacho);
  const auto x86Archive = "!<arch>\n" + archive_member("x86.o/", x86Macho);
  auto universalArchive = fat.substr(0, 48);
  number(universalArchive, 20, armArchive.size(), 4, false);
  number(universalArchive, 36, 48 + armArchive.size(), 4, false); number(universalArchive, 40, x86Archive.size(), 4, false);
  universalArchive += armArchive + x86Archive;
  const auto archiveSlices = inspect(universalArchive);
  require(archiveSlices.valid() && archiveSlices.archive && archiveSlices.universal &&
      n::native_artifact_target_issue(archiveSlices, {O::macos, A::aarch64}, true).empty() &&
      n::native_artifact_target_issue(archiveSlices, {O::macos, A::x86_64}, true).empty(), "universal static archive lost its selected machine slice");
  number(fat, 16, 0xffffffff, 4, false); require(!inspect(fat).valid(), "universal slice escaped its file");
  for (const bool little : {false, true})
    for (const bool wide : {false, true})
    {
      const std::size_t entrySize = wide ? 32 : 20;
      std::string single(8 + entrySize, '\0'); number(single, 0, wide ? 0xcafebabf : 0xcafebabe, 4, little);
      number(single, 4, 1, 4, little); number(single, 8, 0x100000c, 4, little);
      number(single, 16, single.size(), wide ? 8u : 4u, little); number(single, wide ? 24 : 20, armMacho.size(), wide ? 8u : 4u, little);
      single += armMacho;
      require(inspect(single).valid(), "universal header width or byte order was decoded incorrectly");
      single[8 + entrySize + 4] = 7;
      require(!inspect(single).valid(), "universal slice CPU contradicts its declared target");
    }
  const auto wasm = inspect(std::string{"\0asm\1\0\0\0", 8});
  require(wasm.valid() && !wasm.machineEvidenceComplete && !wasm.machines.front().pointerBytes &&
      n::native_artifact_target_issue(wasm, {O::wasi, A::wasm32}).empty(), "WebAssembly magic invented a memory width");
  const std::string wasmHeader{"\0asm\1\0\0\0", 8};
  const auto section = [&](unsigned id, std::string payload) {
    std::string bytes{static_cast<char>(id)}; auto size = payload.size();
    do { const auto next = size & 127; size >>= 7; bytes += static_cast<char>(next | (size ? 128 : 0)); } while (size);
    return bytes + payload;
  };
  const auto memory32 = section(5, std::string{"\1\0\0", 3});
  const auto memory64 = section(5, std::string{"\1\4\0", 3});
  for (const bool wide : {false, true})
  {
    const auto actual = inspect(wasmHeader + (wide ? memory64 : memory32));
    require(actual.valid() && actual.machineEvidenceComplete && actual.machines.front().pointerBytes == (wide ? 8u : 4u), "declared WebAssembly memory width was not observed");
    require(n::native_artifact_target_issue(actual, {O::wasi, wide ? A::wasm32 : A::wasm64}).find("architecture") != std::string::npos,
        "demonstrably incompatible WebAssembly memory model was accepted");
    std::string imports{"\1\3", 2}; imports += "env"; imports += '\6'; imports += "memory";
    imports += '\2'; imports += wide ? '\4' : '\0'; imports += '\0';
    const auto importedMemory = inspect(wasmHeader + section(2, imports));
    require(importedMemory.valid() && importedMemory.machineEvidenceComplete && importedMemory.machines.front().pointerBytes == (wide ? 8u : 4u),
        "imported WebAssembly memory width was not observed");
  }
  const auto mixedMemory = inspect(wasmHeader + section(5, std::string{"\2\0\0\4\0", 5}));
  require(mixedMemory.valid() && !mixedMemory.machineEvidenceComplete && !mixedMemory.machines.front().pointerBytes,
      "mixed WebAssembly memories invented one C/C++ pointer ABI");
  for (const auto &malformedWasm : {
      wasmHeader + memory32 + memory64,
      wasmHeader + section(5, std::string{"\1\1\2\1", 4}),
      wasmHeader + section(5, std::string{"\1\2\0", 3}),
      wasmHeader + section(5, std::string{"\1\0\xff\xff\xff\xff\x1f", 7}),
      wasmHeader + std::string{"\0\xff\xff\xff\xff\x7f", 6},
      wasmHeader + section(5, std::string{"\1\4", 2}),
      wasmHeader + section(5, std::string{"\1\4", 2} + std::string(9, static_cast<char>(255)) + std::string{"\2", 1}),
      wasmHeader + section(2, std::string{"\1\x81\x20", 3} + std::string(4097, 'x')),
      wasmHeader + section(2, std::string{"\1\0\0\xff", 4})})
    require(!inspect(malformedWasm).valid(), "malformed WebAssembly memory metadata was accepted");
  auto sectionFlood = wasmHeader;
  for (unsigned index = 0; index < 65537; ++index) sectionFlood += section(0, {});
  require(!inspect(sectionFlood).valid(), "WebAssembly metadata section budget was not enforced");
  const auto mixedWasmArchive = inspect("!<arch>\n" + archive_member("a.o/", wasmHeader + memory32) + archive_member("b.o/", wasmHeader + memory64));
  require(mixedWasmArchive.valid() && n::native_artifact_target_issue(mixedWasmArchive, {O::wasi, A::wasm32}, true).find("architecture") != std::string::npos,
      "an archive with conflicting WebAssembly memory models bypassed target validation");
#ifdef VIX_TEST_ARTIFACT_COFF_COMPILER
  {
    const auto pathText = [](const fs::path &file) { const auto bytes = file.u8string(); return std::string{bytes.begin(), bytes.end()}; };
    const auto execute = [&](std::vector<std::string> arguments) {
      vix::engine::process::Command command; command.argv = std::move(arguments); command.mergeStdErr = false;
      vix::engine::process::ObservationOptions options; options.standardInput = std::string_view{};
      options.timeout = std::chrono::seconds{15}; options.retainedBytes = 1024 * 1024;
      options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
      const auto result = vix::engine::process::observe(command, options);
      const bool success = result.started && result.exitCode == 0 && !result.terminatingSignal && !result.interrupted && !result.timedOut &&
          result.evidenceComplete && result.captureComplete && result.inputComplete && result.errorMessage.empty();
      if (!success) std::cerr << result.stdoutEvidence << result.stderrEvidence << result.errorMessage << '\n';
      require(success, "installed Clang/LLVM tools could not produce the COFF/PE fixture");
    };
    const auto producer = root.path / "provider source.cpp", consumer = root.path / "consumer source.cpp";
    write(producer, "extern \"C\" __declspec(dllexport) int value(){return 41;}\n");
    write(consumer, "extern \"C\" __declspec(dllimport) int value(); extern \"C\" int main(){return value();}\n");
    for (const auto &[triple, architecture] : {std::pair{"x86_64-pc-windows-msvc", A::x86_64},
        {"aarch64-pc-windows-msvc", A::aarch64}, {"i686-pc-windows-msvc", A::x86_32}})
    {
      const auto prefix = std::string{triple};
      const auto object = root.path / (prefix + ".obj"), clientObject = root.path / (prefix + " consumer.obj");
      const auto dll = root.path / fs::path{std::u8string{prefix.begin(), prefix.end()} + u8" provider é.dll"};
      const auto imports = root.path / (prefix + " imports.lib"), archive = root.path / (prefix + " static.lib");
      const auto pdb = root.path / (prefix + ".pdb"), executable = root.path / (prefix + " consumer.exe");
      for (const auto &[source, output] : {std::pair{producer, object}, std::pair{consumer, clientObject}})
        execute({VIX_TEST_ARTIFACT_COFF_COMPILER, "--target=" + prefix, "-fno-exceptions", "-fno-rtti", "-g", "-gcodeview",
            "-c", pathText(source), "-o", pathText(output)});
      execute({VIX_TEST_ARTIFACT_COFF_LINKER, "/dll", "/noentry", "/nodefaultlib", "/debug:full", "/pdb:" + pathText(pdb),
          "/out:" + pathText(dll), "/implib:" + pathText(imports), pathText(object)});
      execute({VIX_TEST_ARTIFACT_COFF_ARCHIVER, "/out:" + pathText(archive), pathText(object)});
      execute({VIX_TEST_ARTIFACT_COFF_LINKER, "/entry:main", "/subsystem:console", "/nodefaultlib",
          "/out:" + pathText(executable), pathText(clientObject), pathText(imports)});
      const n::NativeSourcePlatform platform{O::windows, architecture};
      for (const auto &file : {object, clientObject, dll, executable, imports, archive})
      {
        const auto information = n::inspect_native_artifact(file);
        require(information.valid() && information.machineEvidenceComplete &&
            n::native_artifact_target_issue(information, platform).empty(), "actual COFF/PE output failed matching-target admission");
        require(!n::native_artifact_target_issue(information, {O::windows, architecture == A::aarch64 ? A::x86_64 : A::aarch64}).empty(),
            "actual COFF/PE output bypassed contradictory-architecture admission");
      }
      const auto imported = n::inspect_native_artifact(imports), compiled = n::inspect_native_artifact(archive);
      require(imported.coffImportLibraries == std::vector<std::string>{pathText(dll.filename())} &&
          !n::native_artifact_target_issue(imported, platform, true).empty(), "actual import library lost its DLL name or claimed static linkage");
      require(compiled.coffImportLibraries.empty() && n::native_artifact_target_issue(compiled, platform, true).empty(),
          "actual compiled static archive was mistaken for an import library");
      require(fs::is_regular_file(pdb) && fs::file_size(pdb) > 0, "debug PE fixture did not produce its requested PDB");
    }
    std::cout << "Actual Clang/LLD COFF/PE and import/static libraries: x86, x86-64, ARM64; Windows execution NOT RUN\n";
  }
#endif
#ifdef VIX_TEST_ARTIFACT_WASM_COMPILER
  {
    const auto source = root.path / "wasm.c"; write(source, "int value(int*p){return *p;}\n");
    for (const bool wide : {false, true})
    {
      const auto object = root.path / (wide ? "memory64.o" : "memory32.o");
      vix::engine::process::Command compile; compile.argv = {VIX_TEST_ARTIFACT_WASM_COMPILER, wide ? "--target=wasm64-wasi" : "--target=wasm32-wasi", "-x", "c", "-c", source.string(), "-o", object.string()};
      require(vix::engine::process::execute(compile).success(), "available Clang could not emit actual WebAssembly memory fixture");
      const auto information = n::inspect_native_artifact(object);
      require(information.valid() && information.machineEvidenceComplete && information.machines.front().pointerBytes == (wide ? 8u : 4u),
          "actual Clang WebAssembly object memory model was not observed");
#ifdef VIX_TEST_ARTIFACT_WASM_LINKER
      const auto module = root.path / (wide ? "memory64.wasm" : "memory32.wasm");
      compile.argv = {VIX_TEST_ARTIFACT_WASM_COMPILER, wide ? "--target=wasm64-wasi" : "--target=wasm32-wasi", "-x", "c", "-nostdlib",
          "-fuse-ld=" VIX_TEST_ARTIFACT_WASM_LINKER, "-Wl,--no-entry", "-Wl,--export=value", source.string(), "-o", module.string()};
      require(vix::engine::process::execute(compile).success(), "available Clang/wasm-ld could not link runtime-free WebAssembly module");
      const auto linked = n::inspect_native_artifact(module);
      require(linked.valid() && linked.machineEvidenceComplete && linked.machines.front().pointerBytes == (wide ? 8u : 4u) &&
          n::native_artifact_target_issue(linked, {O::wasi, wide ? A::wasm32 : A::wasm64}).find("architecture") != std::string::npos,
          "actual linked WebAssembly module bypassed memory model admission");
#endif
    }
  }
#endif
  const auto bitcode = inspect(std::string{"BC\xc0\xde\0\0\0\0", 8});
  require(bitcode.valid() && !bitcode.machineEvidenceComplete && n::native_artifact_target_issue(bitcode, {O::linux_, A::x86_64}).empty(), "bitcode falsely certified an architecture or lost LTO compatibility");
  const auto empty = inspect("!<arch>\n"); require(empty.valid() && empty.archive, "empty self-contained archive lost compatibility");
  require(!n::native_artifact_target_issue(empty, {static_cast<O>(999), A::x86_64}).empty(), "invalid typed target facts bypassed artifact validation");
  const auto mixed = inspect("!<arch>\n" + archive_member("x86.o/", elf(62, true)) + archive_member("arm.o/", elf(183, true)));
  require(mixed.valid() && n::native_artifact_target_issue(mixed, {O::linux_, A::x86_64}, true).find("architecture") != std::string::npos, "mixed-machine archive bypassed target validation");
  for (const auto &bad : {std::string{}, std::string{"!<thin>\n"}, std::string{"!<arch>\ntruncated"}, std::string(64, 'x')})
    require(!inspect(bad).valid(), "invalid or externally backed artifact was accepted");
  auto malformed = "!<arch>\n" + archive_member("unit.o/", elf(62, true)); malformed.replace(8 + 48, 10, "9999999999");
  require(!inspect(malformed).valid(), "archive length escaped its input");
  const auto extended = inspect("!<arch>\n" + archive_member("#1/8", std::string{"file.o\0\0", 8} + elf(62, true)));
  require(extended.valid() && extended.machines.front().architecture == A::x86_64, "BSD extended archive names corrupted member offsets");
  std::string huge{"!<arch>\n"}; const auto index = archive_member("/", "");
  for (unsigned count = 0; count < 65537; ++count) huge += index;
  require(inspect(huge).issue.find("65536") != std::string::npos, "archive member budget was not enforced");

#ifdef VIX_TEST_ARTIFACT_COMPILER
  vix::engine::tests::EnvGuard home("HOME"); home.set((root.path / "home").string());
  Root project, tools;
  const auto relay = tools.path / "observed compiler"; fs::copy_file(fs::absolute(argv[0]), relay);
  write(project.path / "vix.toml", "format=2\n[project]\nname='machine-publication'\n[[targets]]\nname='core'\nkind='static'\nsources=['unit.cpp']\n");
  write(project.path / "unit.cpp", "int value(){return 41;}\n");
  vix::engine::NativeBuildRequest request; request.jobs = 2; request.projectRoot = project.path; request.compiler = relay.string(); request.profile = "release";
  vix::engine::Engine engine; const auto first = engine.build(request);
  if (!first.success()) std::cerr << "reference machine build: " << first.diagnostic << '\n';
  require(first.success() && first.plan.artifacts.size() == 1, "reference machine artifact build failed");
  const auto artifact = first.plan.artifacts.front().path;
  const auto original = vix::engine::sha256_file(artifact);
  write(tools.path / "corrupt-machine", "yes"); write(project.path / "unit.cpp", "int value(){return 42;}\n");
  const auto rejected = engine.build(request);
  require(!rejected.success() && rejected.diagnostic.find("native output is incompatible") != std::string::npos,
      "wrong-machine compiler output was published as a successful native artifact");
  require(vix::engine::sha256_file(artifact) == original, "failed machine validation replaced the previous valid artifact");
  fs::remove(tools.path / "corrupt-machine"); const auto recovered = engine.build(request);
  require(recovered.success() && vix::engine::sha256_file(artifact) != original, "machine validation failure prevented a correct retry");
  require(engine.build(request).execution.tasksRun == 0, "unchanged validated outputs triggered fresh compiler or archiver work");
  const auto imported = project.path / "imported.a";
#if defined(__aarch64__)
  write(imported, "!<arch>\n" + archive_member("foreign.o/", elf(62, true)));
#else
  write(imported, "!<arch>\n" + archive_member("foreign.o/", elf(183, true)));
#endif
  write(project.path / "vix.toml", "format=2\n[project]\nname='incompatible-import'\n[[targets]]\nname='foreign'\nkind='static'\nartifact='imported.a'\n");
  request.target = "foreign";
  const auto incompatible = engine.build(request);
  if (incompatible.success() || incompatible.diagnostic.find("architecture") == std::string::npos)
    std::cerr << "import admission diagnostic: " << incompatible.diagnostic << '\n';
  require(!incompatible.success() && incompatible.execution.tasksRun == 0 && incompatible.diagnostic.find("architecture") != std::string::npos,
      "incompatible imported machine was not diagnosed before linker execution");
#endif
  std::cout << checks << " native artifact format checks passed\n";
}
