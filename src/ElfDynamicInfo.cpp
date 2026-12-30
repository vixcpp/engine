#include <vix/engine/ElfDynamicInfo.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include "ElfMachine.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <limits>
#include <span>

namespace vix::engine
{
  bool ElfDynamicInfo::needs_library(std::string_view name) const
  { return std::find(needed.begin(), needed.end(), name) != needed.end(); }

  bool elf_dynamic_search_path_contains(std::span<const std::string> records, std::string_view path)
  {
    for (const auto &listed : records)
    {
      std::size_t start = 0;
      while (start <= listed.size())
      {
        const auto end = listed.find(':', start);
        if (std::string_view{listed}.substr(start, end - start) == path) return true;
        if (end == std::string::npos) break;
        start = end + 1;
      }
    }
    return false;
  }
  bool ElfDynamicInfo::has_search_path(std::string_view path) const
  { return elf_dynamic_search_path_contains(searchPaths, path); }
  namespace
  {
    using Bytes = std::span<const unsigned char>;
    constexpr std::uint64_t etExecutable = 2, etDynamicObject = 3;
    constexpr std::uint64_t ptLoad = 1, ptDynamic = 2, ptInterpreter = 3;
    constexpr std::uint64_t dtNull = 0, dtNeeded = 1, dtStringTable = 5, dtStringSize = 10;
    constexpr std::uint64_t dtSoname = 14, dtRpath = 15, dtRunpath = 29, dtFlags1 = 0x6ffffffb;
    constexpr std::uint64_t df1Pie = 0x08000000;
    std::uint64_t integer(Bytes data, std::size_t offset, std::size_t count, bool little)
    {
      std::uint64_t value = 0;
      for (std::size_t index = 0; index < count; ++index)
        value |= static_cast<std::uint64_t>(data[offset + index]) << (8 * (little ? index : count - index - 1));
      return value;
    }
    struct Reader
    {
      std::ifstream input;
      std::uint64_t size{0};
      explicit Reader(const std::filesystem::path &path)
      {
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error) || error) return;
        input.open(path, std::ios::binary | std::ios::ate);
        if (input)
        {
          const auto end = input.tellg();
          if (end < 0) input.setstate(std::ios::failbit);
          else size = static_cast<std::uint64_t>(end);
        }
      }
      bool read(std::uint64_t offset, std::span<unsigned char> data)
      {
        if (offset > size || data.size() > size - offset ||
            offset > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max())) return false;
        input.clear(); input.seekg(static_cast<std::streamoff>(offset));
        input.read(reinterpret_cast<char *>(data.data()), static_cast<std::streamsize>(data.size()));
        return static_cast<bool>(input);
      }
      bool string(std::uint64_t table, std::uint64_t length, std::uint64_t index, std::string &value)
      {
        if (index >= length || table > size || length > size - table) return false;
        const auto count = std::min(length - index, std::uint64_t{8192});
        input.clear(); input.seekg(static_cast<std::streamoff>(table + index)); value.clear();
        for (std::uint64_t position = 0; position < count; ++position)
        {
          char byte = 0; input.get(byte);
          if (!input) return false;
          if (byte == '\0') return true;
          value.push_back(byte);
        }
        return false;
      }
    };
    struct Segment
    { std::uint64_t offset{0}, address{0}, fileSize{0}, memorySize{0}; };

    std::optional<ElfDynamicInfo> inspect(const std::filesystem::path &binary,
        const native::NativeSourcePlatform &target, bool hostOnly, std::string &diagnostic)
    {
      diagnostic.clear();
      const auto fail = [&](const char *message) -> std::optional<ElfDynamicInfo> { diagnostic = message; return std::nullopt; };
      if (!target.architecture || (target.operatingSystem != native::NativeOperatingSystem::linux_ &&
          target.operatingSystem != native::NativeOperatingSystem::android))
        return fail("ELF runtime inspection requires an explicit Linux or Android target architecture");
      Reader reader(binary);
      if (!reader.input.is_open() || !reader.input) return fail("cannot inspect the built executable's runtime dependencies");
      std::array<unsigned char, 64> header{};
      if (!reader.read(0, std::span{header}.first(16)) || header[0] != 0x7f || header[1] != 'E' ||
          header[2] != 'L' || header[3] != 'F' || (header[4] != 1 && header[4] != 2) ||
          (header[5] != 1 && header[5] != 2) || header[6] != 1)
        return fail("built executable is not a supported ELF file");
      const bool wide = header[4] == 2, little = header[5] == 1;
      if (hostOnly && (!wide || !little)) return fail("built executable is not a supported Linux host ELF file");
      if (!reader.read(0, std::span{header}.first(wide ? 64u : 52u))) return fail("built executable has a truncated ELF header");
      const auto machine = native::detail::elf_architecture(integer(header, 18, 2, little));
      const bool targetWide = target.architecture != native::NativeArchitecture::x86_32 &&
          target.architecture != native::NativeArchitecture::arm32;
      if (!machine || machine != target.architecture || wide != targetWide ||
          (!little && (machine == native::NativeArchitecture::x86_32 || machine == native::NativeArchitecture::x86_64)))
        return fail("ELF machine, width or byte order contradicts the selected target");
      const auto type = integer(header, 16, 2, little);
      const auto headerSize = wide ? 56u : 32u;
      const auto programOffset = integer(header, wide ? 32u : 28u, wide ? 8u : 4u, little);
      const auto count = integer(header, wide ? 56u : 44u, 2, little);
      if ((type != etExecutable && type != etDynamicObject) || integer(header, 20, 4, little) != 1 ||
          integer(header, wide ? 54u : 42u, 2, little) != headerSize || count > 1024 ||
          programOffset > reader.size || count > (reader.size - programOffset) / headerSize)
        return fail("built executable has invalid ELF program headers");
      std::vector<Segment> loads;
      std::optional<Segment> dynamic;
      bool interpreter = false;
      for (std::uint64_t index = 0; index < count; ++index)
      {
        std::array<unsigned char, 56> entry{};
        if (!reader.read(programOffset + index * headerSize, std::span{entry}.first(headerSize)))
          return fail("built executable has invalid ELF program headers");
        const auto segmentType = integer(entry, 0, 4, little);
        Segment segment{integer(entry, wide ? 8u : 4u, wide ? 8u : 4u, little),
            integer(entry, wide ? 16u : 8u, wide ? 8u : 4u, little),
            integer(entry, wide ? 32u : 16u, wide ? 8u : 4u, little),
            integer(entry, wide ? 40u : 20u, wide ? 8u : 4u, little)};
        if (segmentType == ptLoad)
        {
          const auto maximum = wide ? std::numeric_limits<std::uint64_t>::max() : std::uint64_t{0xffffffff};
          if (segment.fileSize > segment.memorySize || segment.offset > reader.size ||
              segment.fileSize > reader.size - segment.offset || segment.memorySize > maximum - segment.address)
            return fail("built executable has an invalid ELF load segment");
          loads.push_back(segment);
        }
        else if (segmentType == ptDynamic)
        {
          if (dynamic) return fail("built executable has multiple ELF dynamic segments");
          dynamic = segment;
        }
        else if (segmentType == ptInterpreter) interpreter = true;
      }
      ElfDynamicInfo result; result.sharedLibrary = type == etDynamicObject && !interpreter;
      if (!dynamic) return result;
      const std::uint64_t entrySize = wide ? 16u : 8u;
      if (dynamic->fileSize > 1024 * 1024 || dynamic->fileSize % entrySize != 0 ||
          dynamic->offset > reader.size || dynamic->fileSize > reader.size - dynamic->offset)
        return fail("built executable has an invalid ELF dynamic segment");
      unsigned mappings = 0;
      for (const auto &load : loads)
        if (dynamic->address >= load.address)
        {
          const auto delta = dynamic->address - load.address;
          if (delta <= load.fileSize && dynamic->fileSize <= load.fileSize - delta)
          {
            if (load.offset + delta != dynamic->offset) return fail("built executable has an inconsistent ELF dynamic mapping");
            ++mappings;
          }
        }
      if (mappings != 1) return fail("built executable has an ambiguous or unmapped ELF dynamic segment");
      std::uint64_t stringAddress = 0, stringSize = 0;
      std::vector<std::uint64_t> dependencies, paths;
      std::optional<std::uint64_t> soname;
      bool terminated = false, flagsSeen = false;
      for (std::uint64_t index = 0; index < dynamic->fileSize / entrySize; ++index)
      {
        std::array<unsigned char, 16> entry{};
        if (!reader.read(dynamic->offset + index * entrySize, std::span{entry}.first(static_cast<std::size_t>(entrySize))))
          return fail("built executable has unreadable ELF dynamic entries");
        const auto tag = integer(entry, 0, wide ? 8u : 4u, little);
        const auto value = integer(entry, wide ? 8u : 4u, wide ? 8u : 4u, little);
        if (tag == dtNull) { terminated = true; break; }
        if (tag == dtStringTable)
        { if (stringAddress || !value) return fail("built executable has invalid or duplicate ELF string tables"); stringAddress = value; }
        else if (tag == dtStringSize)
        { if (stringSize || !value) return fail("built executable has invalid or duplicate ELF string table sizes"); stringSize = value; }
        else if (tag == dtNeeded)
        {
          if (dependencies.size() >= 256) return fail("ELF dependency metadata exceeds 256 library names");
          dependencies.push_back(value);
        }
        else if (tag == dtSoname)
        { if (soname) return fail("built executable has multiple ELF SONAME entries"); soname = value; }
        else if (tag == dtRpath || tag == dtRunpath)
        {
          if (paths.size() >= 16) return fail("ELF runtime metadata exceeds 16 search paths");
          paths.push_back(value);
        }
        else if (tag == dtFlags1)
        {
          if (flagsSeen) return fail("built executable has multiple ELF FLAGS_1 entries");
          flagsSeen = true;
          if ((value & df1Pie) != 0) result.sharedLibrary = false; // DF_1_PIE.
        }
      }
      if (!terminated) return fail("built executable has unterminated ELF dynamic entries");
      if (!stringAddress && !stringSize && dependencies.empty() && paths.empty() && !soname) return result;
      if (!stringAddress || !stringSize || stringSize > 16 * 1024 * 1024)
        return fail("built executable has no usable ELF dynamic string table");
      std::optional<std::uint64_t> table;
      for (const auto &load : loads)
        if (stringAddress >= load.address)
        {
          const auto delta = stringAddress - load.address;
          if (delta <= load.fileSize && stringSize <= load.fileSize - delta)
          {
            if (table) return fail("built executable has an ambiguous ELF dynamic string table");
            table = load.offset + delta;
          }
        }
      if (!table) return fail("built executable has an unmapped ELF dynamic string table");
      for (const auto offset : dependencies)
      {
        std::string value;
        if (!reader.string(*table, stringSize, offset, value)) return fail("built executable has an invalid ELF library name");
        result.needed.push_back(std::move(value));
      }
      if (soname)
      {
        std::string value;
        if (!reader.string(*table, stringSize, *soname, value)) return fail("built executable has an invalid ELF SONAME");
        result.soname = std::move(value);
      }
      for (const auto offset : paths)
      {
        std::string value;
        if (!reader.string(*table, stringSize, offset, value)) return fail("built executable has an invalid ELF runtime search path");
        result.searchPaths.push_back(std::move(value));
      }
      return result;
    }
  }

  std::optional<ElfDynamicInfo> inspect_elf_dynamic(const std::filesystem::path &binary,
      const native::NativeSourcePlatform &target, std::string &diagnostic)
  { return inspect(binary, target, false, diagnostic); }

  std::optional<ElfDynamicInfo> inspect_elf_dynamic(const std::filesystem::path &binary, std::string &diagnostic)
  {
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
    return inspect(binary, native::native_host_source_platform(), true, diagnostic);
#else
    (void)binary;
    diagnostic = "automatic runtime bundling is not qualified on this platform";
    return std::nullopt;
#endif
  }
}
