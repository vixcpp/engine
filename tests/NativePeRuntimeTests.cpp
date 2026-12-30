#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/NativeRuntime.hpp>
#include "../src/CompilerToolQueryDirectory.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace n = vix::engine::native;
namespace fs = std::filesystem;
namespace
{
  unsigned checks = 0;
  void require(bool condition, const char *message) { ++checks; if (!condition) throw std::runtime_error(message); }
  void number(std::string &bytes, std::size_t offset, std::uint32_t value, unsigned count)
  { for (unsigned i = 0; i < count; ++i) bytes.at(offset + i) = static_cast<char>((value >> (i * 8)) & 255u); }
  std::string image()
  {
    std::string bytes(1024, '\0'); bytes[0] = 'M'; bytes[1] = 'Z'; number(bytes, 60, 128, 4);
    bytes.replace(128, 4, "PE\0\0", 4); number(bytes, 132, 0x8664, 2); number(bytes, 134, 1, 2);
    number(bytes, 148, 240, 2); number(bytes, 150, 0x2022, 2); number(bytes, 152, 0x20b, 2);
    number(bytes, 212, 512, 4); number(bytes, 260, 16, 4);
    number(bytes, 264, 4224, 4); number(bytes, 268, 40, 4);
    number(bytes, 272, 4096, 4); number(bytes, 276, 40, 4);
    number(bytes, 368, 4352, 4); number(bytes, 372, 64, 4);
    bytes.replace(392, 6, ".rdata"); number(bytes, 404, 4096, 4); number(bytes, 408, 512, 4); number(bytes, 412, 512, 4);
    number(bytes, 524, 4160, 4); bytes.replace(576, 12, "provider.dll");
    number(bytes, 652, 4320, 4); bytes.replace(736, 11, "fixture.dll");
    number(bytes, 768, 1, 4); number(bytes, 772, 4432, 4); bytes.replace(848, 11, "delayed.dll");
    return bytes;
  }
}
int main()
{
  try
  {
    n::detail::CompilerToolQueryDirectory temporary;
    require(!temporary.path.empty(), "cannot claim isolated PE runtime fixture");
    const auto file = temporary.path / "fixture.dll";
    const auto inspect = [&](const std::string &bytes) {
      std::ofstream output(file, std::ios::binary); output.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); output.close();
      require(output.good(), "cannot write PE fixture"); return n::inspect_native_artifact(file);
    };
    const auto original = image(); const auto valid = inspect(original);
    require(valid.valid() && valid.peImages.size() == 1 && valid.peImages.front().dynamicLibrary &&
        valid.peImages.front().exportName == "fixture.dll" &&
        valid.peImages.front().imports == std::vector<std::string>{"provider.dll", "delayed.dll"},
        "PE runtime import/export facts were not preserved");
    std::string issue;
    const auto runtime = n::inspect_native_runtime(file, {n::NativeOperatingSystem::windows, n::NativeArchitecture::x86_64}, issue);
    require(runtime && runtime->sharedLibrary && runtime->name == "fixture.dll" &&
        runtime->dependencies == std::vector<std::string>{"provider.dll", "delayed.dll"}, "normalized PE runtime evidence was lost");
    auto bytes = original; number(bytes, 150, 0x22, 2);
    require(inspect(bytes).valid() && !inspect(bytes).peImages.front().dynamicLibrary, "executable was classified as a DLL");
    bytes = original; number(bytes, 264, 0, 4); number(bytes, 268, 0, 4);
    require(inspect(bytes).valid() && !inspect(bytes).peImages.front().exportName, "missing export identity was invented");
    const auto reject = [&](const std::string &bad, std::string_view expected) {
      const auto result = inspect(bad);
      require(!result.valid() && result.issue.find(expected) != result.issue.npos, "invalid PE fixture did not identify its expected failure");
    };
    bytes = original; number(bytes, 260, 65, 4); reject(bytes, "directory table");
    bytes = original; number(bytes, 260, 17, 4); reject(bytes, "directory table");
    bytes = original; number(bytes, 412, 2048, 4); reject(bytes, "section raw extent");
    bytes = original; number(bytes, 404, 0xffffff80u, 4); reject(bytes, "section raw extent");
    bytes = original; number(bytes, 134, 2, 2); bytes.replace(432, 40, bytes.substr(392, 40)); reject(bytes, "RVA regions overlap");
    bytes = original; number(bytes, 272, 0xfffffff0u, 4); reject(bytes, "outside file-backed data");
    bytes = original; number(bytes, 276, 20, 4); reject(bytes, "bounded terminator");
    bytes = original; number(bytes, 276, 16 * 1024 * 1024 + 1, 4); reject(bytes, "directory extent");
    bytes = original; number(bytes, 524, 4607, 4); bytes.back() = 'x'; reject(bytes, "import name");
    bytes = original; bytes[578] = '\x1b'; reject(bytes, "import name");
    bytes = original; number(bytes, 652, 0xfffffff0u, 4); reject(bytes, "export name");
    bytes = original; number(bytes, 768, 0, 4); reject(bytes, "RVA-based");
    bytes = original; number(bytes, 368, 0, 4); reject(bytes, "directory extent");
    require(inspect(original).valid(), "repeated PE analysis retained a prior error");
    std::cout << checks << " bounded PE runtime metadata checks passed; no image executed\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
