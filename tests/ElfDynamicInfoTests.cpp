#include <vix/engine/ElfDynamicInfo.hpp>
#include <elf.h>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>
namespace fs = std::filesystem;
namespace
{
  void require(bool value, const char *message)
  { if (!value) { std::cerr << message << '\n'; std::exit(1); } }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        auto candidate = fs::temp_directory_path() / ("vix-elf-metadata-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = candidate; return; }
      }
      std::exit(1);
    }
    ~Root() { std::error_code error; fs::remove_all(path, error); }
  };
  void fixture(const fs::path &file, unsigned needed = 1, unsigned searchPaths = 1,
      bool terminated = true, bool duplicateDynamic = false, bool wrongMapping = false, bool pie = false)
  {
    std::vector<Elf64_Dyn> entries;
    const auto add = [&](Elf64_Sxword tag, Elf64_Xword value) { Elf64_Dyn entry{}; entry.d_tag = tag; entry.d_un.d_val = value; entries.push_back(entry); };
    std::string strings(1, '\0');
    const auto name = [&](std::string_view text) { const auto index = strings.size(); strings.append(text); strings.push_back('\0'); return index; };
    const auto soname = name("libprobe.so"), library = name("libc.so.6"), search = name("$ORIGIN");
    add(DT_STRTAB, 0x3000); add(DT_STRSZ, strings.size()); add(DT_SONAME, soname);
    for (unsigned i = 0; i < needed; ++i) add(DT_NEEDED, library);
    for (unsigned i = 0; i < searchPaths; ++i) add(DT_RUNPATH, search);
    if (pie) add(DT_FLAGS_1, DF_1_PIE);
    if (terminated) add(DT_NULL, 0);
    std::vector<char> image(0x3200, '\0');
    Elf64_Ehdr header{}; std::memcpy(header.e_ident, ELFMAG, SELFMAG);
    header.e_ident[EI_CLASS] = ELFCLASS64; header.e_ident[EI_DATA] = ELFDATA2LSB; header.e_ident[EI_VERSION] = EV_CURRENT;
    header.e_type = ET_DYN; header.e_version = EV_CURRENT;
#if defined(__aarch64__)
    header.e_machine = EM_AARCH64;
#else
    header.e_machine = EM_X86_64;
#endif
    header.e_phoff = sizeof(header); header.e_phentsize = sizeof(Elf64_Phdr); header.e_phnum = duplicateDynamic ? 3 : 2;
    Elf64_Phdr load{}; load.p_type = PT_LOAD; load.p_filesz = image.size(); load.p_memsz = image.size();
    Elf64_Phdr dynamic{}; dynamic.p_type = PT_DYNAMIC; dynamic.p_offset = 0x100; dynamic.p_vaddr = wrongMapping ? 0x200 : 0x100;
    dynamic.p_filesz = entries.size() * sizeof(Elf64_Dyn); dynamic.p_memsz = dynamic.p_filesz;
    std::memcpy(image.data(), &header, sizeof(header)); std::memcpy(image.data() + sizeof(header), &load, sizeof(load));
    std::memcpy(image.data() + sizeof(header) + sizeof(load), &dynamic, sizeof(dynamic));
    if (duplicateDynamic) std::memcpy(image.data() + sizeof(header) + 2 * sizeof(load), &dynamic, sizeof(dynamic));
    std::memcpy(image.data() + dynamic.p_offset, entries.data(), entries.size() * sizeof(Elf64_Dyn));
    std::memcpy(image.data() + 0x3000, strings.data(), strings.size());
    std::ofstream output(file, std::ios::binary); output.write(image.data(), static_cast<std::streamsize>(image.size())); require(output.good(), "cannot write ELF fixture");
  }
}
int main()
{
  Root root; const auto file = root.path / "metadata.elf"; std::string diagnostic;
  fixture(file); const auto valid = vix::engine::inspect_elf_dynamic(file, diagnostic);
  require(valid && valid->sharedLibrary && valid->soname == "libprobe.so" && valid->needs_library("libc.so.6") && valid->has_search_path("$ORIGIN"), "valid ELF metadata was lost");
  fixture(file, 1, 1, true, false, false, true);
  const auto pie = vix::engine::inspect_elf_dynamic(file, diagnostic);
  require(pie && !pie->sharedLibrary, "a PIE dynamic image was classified as an importable shared library");
  fixture(file, 256, 16); require(vix::engine::inspect_elf_dynamic(file, diagnostic).has_value(), "ELF metadata limits rejected their supported boundary");
  fixture(file, 257); require(!vix::engine::inspect_elf_dynamic(file, diagnostic) && diagnostic.find("256 library") != diagnostic.npos, "repeated ELF dependencies caused unbounded metadata expansion");
  fixture(file, 1, 17); require(!vix::engine::inspect_elf_dynamic(file, diagnostic) && diagnostic.find("16 search") != diagnostic.npos, "ELF search path metadata exceeded its bound");
  fixture(file, 1, 1, false); require(!vix::engine::inspect_elf_dynamic(file, diagnostic), "unterminated ELF dynamic metadata was trusted");
  fixture(file, 1, 1, true, true); require(!vix::engine::inspect_elf_dynamic(file, diagnostic) && diagnostic.find("multiple ELF dynamic") != diagnostic.npos, "ambiguous ELF dynamic segments were trusted");
  fixture(file, 1, 1, true, false, true); require(!vix::engine::inspect_elf_dynamic(file, diagnostic) && diagnostic.find("inconsistent ELF dynamic mapping") != diagnostic.npos, "ELF file offsets were trusted over different loader mappings");
}
