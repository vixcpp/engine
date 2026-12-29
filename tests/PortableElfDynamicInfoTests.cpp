#include <vix/engine/ElfDynamicInfo.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <utility>
#include <vector>
#if defined(__linux__) || defined(__APPLE__)
#include <sys/stat.h>
#endif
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
      for (unsigned attempt = 0; attempt != 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix portable ELF " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = candidate; return; }
      }
      throw std::runtime_error("cannot create portable ELF fixture");
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
  };
  struct Image
  {
    bool wide, little;
    std::vector<unsigned char> data = std::vector<unsigned char>(0x700, 0);
    std::vector<std::pair<std::uint64_t, std::uint64_t>> tags;
    explicit Image(bool large, bool lowFirst) : wide(large), little(lowFirst)
    {
      data[0] = 0x7f; data[1] = 'E'; data[2] = 'L'; data[3] = 'F';
      data[4] = wide ? 2 : 1; data[5] = little ? 1 : 2; data[6] = 1;
      put(16, 3, 2); put(18, wide ? 183 : 40, 2); put(20, 1, 4);
      put(wide ? 32u : 28u, 64, wide ? 8u : 4u);
      put(wide ? 52u : 40u, wide ? 64u : 52u, 2);
      put(wide ? 54u : 42u, wide ? 56u : 32u, 2); put(wide ? 56u : 44u, 2, 2);
      program(64, 1, 0, 0, data.size(), data.size());
      std::string strings(1, '\0');
      const auto name = [&](std::string_view value) {
        const auto index = strings.size(); strings.append(value); strings.push_back('\0'); return index;
      };
      const auto soname = name("libprobe.so"), needed = name("libruntime.so"), rpath = name("$ORIGIN");
      for (std::size_t index = 0; index < strings.size(); ++index) data[0x500 + index] = static_cast<unsigned char>(strings[index]);
      tags = {{5, 0x500}, {10, strings.size()}, {14, soname}, {1, needed}, {29, rpath}, {0, 0}};
      dynamic();
    }
    void put(std::size_t offset, std::uint64_t value, std::size_t bytes)
    {
      require(offset <= data.size() && bytes <= data.size() - offset, "invalid test image writer bounds");
      for (std::size_t index = 0; index < bytes; ++index)
        data[offset + index] = static_cast<unsigned char>((value >> (8 * (little ? index : bytes - index - 1))) & 0xff);
    }
    void program(std::size_t offset, std::uint64_t type, std::uint64_t file, std::uint64_t address,
        std::uint64_t size, std::uint64_t memory)
    {
      put(offset, type, 4);
      put(offset + (wide ? 8u : 4u), file, wide ? 8u : 4u);
      put(offset + (wide ? 16u : 8u), address, wide ? 8u : 4u);
      put(offset + (wide ? 32u : 16u), size, wide ? 8u : 4u);
      put(offset + (wide ? 40u : 20u), memory, wide ? 8u : 4u);
    }
    void dynamic()
    {
      const std::size_t stride = wide ? 16 : 8;
      program(64 + (wide ? 56u : 32u), 2, 0x180, 0x180, tags.size() * stride, tags.size() * stride);
      for (std::size_t index = 0; index < tags.size(); ++index)
      { put(0x180 + index * stride, tags[index].first, stride / 2); put(0x180 + index * stride + stride / 2, tags[index].second, stride / 2); }
    }
    void write(const fs::path &path) const
    {
      std::ofstream file(path, std::ios::binary);
      file.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
      require(file.good(), "cannot write portable ELF fixture");
    }
  };
}
int main()
{
  try
  {
    Root root; const auto file = root.path / "metadata.elf";
    std::string diagnostic;
    const n::NativeSourcePlatform arm{n::NativeOperatingSystem::android, n::NativeArchitecture::aarch64};
    require(!vix::engine::inspect_elf_dynamic(root.path, arm, diagnostic), "a directory was opened as an ELF image");
#if defined(__linux__) || defined(__APPLE__)
    const auto pipe = root.path / "special file";
    require(::mkfifo(pipe.c_str(), 0600) == 0, "cannot create special ELF input fixture");
    require(!vix::engine::inspect_elf_dynamic(pipe, arm, diagnostic), "a special file was opened as ELF metadata");
#endif
    for (const bool wide : {false, true}) for (const bool little : {false, true})
    {
      const n::NativeSourcePlatform target{n::NativeOperatingSystem::android,
          wide ? n::NativeArchitecture::aarch64 : n::NativeArchitecture::arm32};
      Image image(wide, little); image.write(file);
      const auto valid = vix::engine::inspect_elf_dynamic(file, target, diagnostic);
      require(valid && diagnostic.empty() && valid->sharedLibrary && valid->soname == "libprobe.so" &&
          valid->needs_library("libruntime.so") && valid->has_search_path("$ORIGIN"), "portable ELF metadata lost byte order, width or library names");
      const auto reject = [&](const Image &malformed, std::string_view reason) {
        malformed.write(file);
        const auto result = vix::engine::inspect_elf_dynamic(file, target, diagnostic);
        require(!result && diagnostic.find(reason) != std::string::npos, "malformed ELF did not fail for its specific loader metadata violation");
      };
      auto partial = image; partial.program(64 + (wide ? 56u : 32u), 2, 0x180, 0x180, image.tags.size() * (wide ? 16u : 8u) + 1, 128);
      reject(partial, "invalid ELF dynamic segment");
      auto inconsistent = image; inconsistent.program(64 + (wide ? 56u : 32u), 2, 0x180, 0x188, image.tags.size() * (wide ? 16u : 8u), 128);
      reject(inconsistent, "inconsistent ELF dynamic mapping");
      auto unterminated = image; unterminated.tags.back() = {1, 1}; unterminated.dynamic(); reject(unterminated, "unterminated");
      auto unmapped = image; unmapped.tags.front().second = 0x9000; unmapped.dynamic(); reject(unmapped, "unmapped ELF dynamic string table");
      auto duplicate = image; duplicate.tags.insert(duplicate.tags.end() - 1, {5, 0x500}); duplicate.dynamic(); reject(duplicate, "duplicate ELF string tables");
      auto flags = image; flags.tags.insert(flags.tags.end() - 1, {0x6ffffffb, 0x08000000}); flags.dynamic(); flags.write(file);
      const auto pie = vix::engine::inspect_elf_dynamic(file, target, diagnostic);
      require(pie && !pie->sharedLibrary && diagnostic.empty(), "PIE flag was ignored or an old parser error survived success");
      flags.tags.insert(flags.tags.end() - 1, {0x6ffffffb, 0}); flags.dynamic(); reject(flags, "multiple ELF FLAGS_1");
      image.write(file);
      const n::NativeSourcePlatform other{n::NativeOperatingSystem::android, n::NativeArchitecture::x86_64};
      require(!vix::engine::inspect_elf_dynamic(file, other, diagnostic) && diagnostic.find("contradicts") != std::string::npos,
          "a different ELF machine was accepted as the declared target");
      const n::NativeSourcePlatform nonElf{n::NativeOperatingSystem::wasi, n::NativeArchitecture::wasm32};
      require(!vix::engine::inspect_elf_dynamic(file, nonElf, diagnostic) && diagnostic.find("Linux or Android") != std::string::npos,
          "ELF data was interpreted as a WASI target runtime");
      auto truncated = image; truncated.data.resize(20); reject(truncated, "truncated ELF header");
    }
    std::puts("portable ELF32/ELF64 metadata, byte orders, targets and malformed loader mappings passed");
  }
  catch (const std::exception &error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
