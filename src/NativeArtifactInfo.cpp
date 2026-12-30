#include <vix/engine/NativeArtifactInfo.hpp>
#include "ElfMachine.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <limits>
#include <span>
#include <string_view>

namespace vix::engine::native
{
  namespace
  {
    using Bytes = std::span<const unsigned char>;
    std::uint64_t integer(Bytes bytes, std::size_t offset, std::size_t count, bool little = true)
    {
      std::uint64_t result = 0;
      for (std::size_t index = 0; index < count; ++index)
        result |= static_cast<std::uint64_t>(bytes[offset + index]) << (8 * (little ? index : count - index - 1));
      return result;
    }
    std::optional<std::uint64_t> decimal(std::string_view text)
    {
      while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
      if (text.empty()) return std::nullopt;
      std::uint64_t value = 0;
      const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
      if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return std::nullopt;
      return value;
    }
    std::optional<NativeArchitecture> coff_arch(std::uint64_t machine)
    {
      switch (machine)
      {
      case 0x14c: return NativeArchitecture::x86_32;
      case 0x8664: return NativeArchitecture::x86_64;
      case 0x1c0: case 0x1c4: return NativeArchitecture::arm32;
      case 0xaa64: return NativeArchitecture::aarch64;
      default: return std::nullopt;
      }
    }
    std::optional<NativeArchitecture> macho_arch(std::uint64_t machine)
    {
      switch (machine)
      {
      case 7: return NativeArchitecture::x86_32;
      case 12: return NativeArchitecture::arm32;
      case 0x1000007: return NativeArchitecture::x86_64;
      case 0x100000c: return NativeArchitecture::aarch64;
      default: return std::nullopt;
      }
    }
    std::uint32_t machine_width(NativeArchitecture architecture)
    { return architecture == NativeArchitecture::x86_32 || architecture == NativeArchitecture::arm32 ||
        architecture == NativeArchitecture::wasm32 ? 4u : 8u; }

    struct Reader
    {
      std::ifstream input;
      std::uint64_t size{0};
      std::size_t budget{16 * 1024 * 1024};
      std::size_t members{0};
      std::size_t coffSections{0}, coffDirectiveBytes{0};
      NativeArtifactInfo result;
      explicit Reader(const std::filesystem::path &path)
      {
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error) || error)
        { result.issue = "native artifact is not a readable regular file"; return; }
        const auto length = std::filesystem::file_size(path, error);
        if (error || length > static_cast<std::uintmax_t>(std::numeric_limits<std::streamoff>::max()))
          result.issue = "native artifact length cannot be inspected";
        else
        {
          size = static_cast<std::uint64_t>(length); input.open(path, std::ios::binary);
          if (!input) result.issue = "native artifact is not a readable regular file";
        }
      }
      bool fail(std::string text) { result.issue = std::move(text); return false; }
      bool read(std::uint64_t offset, std::span<unsigned char> bytes)
      {
        if (bytes.size() > budget) return fail("native artifact inspection exceeds its header budget");
        if (offset > size || bytes.size() > size - offset) return fail("native artifact header is truncated");
        budget -= bytes.size(); input.clear(); input.seekg(static_cast<std::streamoff>(offset));
        input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return (input.gcount() == static_cast<std::streamsize>(bytes.size()) && !input.bad()) || fail("cannot read native artifact header");
      }
      bool pe_runtime(std::uint64_t base, std::uint64_t length, std::uint64_t pe, Bytes header, std::uint64_t optionalSize)
      {
        if (result.peImages.size() >= 64) return fail("native PE exceeds 64 image records");
        const bool wide = integer(header, 24, 2) == 0x20b;
        std::vector<unsigned char> optional(static_cast<std::size_t>(optionalSize));
        if (!read(base + pe + 24, optional)) return false;
        const auto directoryOffset = wide ? 112u : 96u;
        const auto directoryCount = integer(optional, wide ? 108 : 92, 4);
        if (directoryCount > 64 || directoryCount > (optionalSize - directoryOffset) / 8)
          return fail("native PE data directory table is invalid");
        const auto sectionCount = integer(header, 6, 2);
        const auto sectionTable = pe + 24 + optionalSize;
        if (sectionTable > length || sectionCount > (length - sectionTable) / 40 || sectionCount > 65536 - coffSections)
          return fail("native PE section table is truncated or excessive");
        coffSections += static_cast<std::size_t>(sectionCount);
        struct Region { std::uint64_t rva, offset, bytes; };
        std::vector<Region> regions;
        const auto headerBytes = integer(optional, 60, 4);
        if (headerBytes > length) return fail("native PE header extent is invalid");
        if (headerBytes) regions.push_back({0, 0, headerBytes});
        for (std::uint64_t index = 0; index < sectionCount; ++index)
        {
          std::array<unsigned char, 40> section{};
          if (!read(base + sectionTable + index * 40, section)) return false;
          const auto rva = integer(section, 12, 4), count = integer(section, 16, 4), offset = integer(section, 20, 4);
          if (offset > length || count > length - offset || count > 0x100000000ull - rva)
            return fail("native PE section raw extent is invalid");
          if (count) regions.push_back({rva, offset, count});
        }
        std::sort(regions.begin(), regions.end(), [](const auto &left, const auto &right) { return left.rva < right.rva; });
        for (std::size_t index = 1; index < regions.size(); ++index)
          if (regions[index].rva < regions[index - 1].rva + regions[index - 1].bytes)
            return fail("native PE file-backed RVA regions overlap");
        const auto regionAt = [&](std::uint64_t rva) -> const Region * {
          const auto next = std::upper_bound(regions.begin(), regions.end(), rva,
              [](std::uint64_t value, const Region &region) { return value < region.rva; });
          if (next == regions.begin()) return nullptr;
          const auto &region = *std::prev(next);
          return rva - region.rva < region.bytes ? &region : nullptr;
        };
        const auto locate = [&](std::uint64_t rva, std::uint64_t count) -> std::optional<std::uint64_t> {
          const auto *region = regionAt(rva);
          if (!region || count > region->bytes - (rva - region->rva)) return std::nullopt;
          return region->offset + rva - region->rva;
        };
        const auto string = [&](std::uint64_t rva, std::string &value) {
          value.clear();
          const auto *region = regionAt(rva);
          if (!region) return false;
          std::array<unsigned char, 4096> bytes{};
          const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(bytes.size(), region->bytes - (rva - region->rva)));
          if (!read(base + region->offset + rva - region->rva, std::span{bytes}.first(count))) return false;
          for (std::size_t index = 0; index < count; ++index)
          {
            if (!bytes[index]) return !value.empty();
            if (bytes[index] < 32 || bytes[index] == 127) return false;
            value.push_back(static_cast<char>(bytes[index]));
          }
          return false;
        };
        NativePeImage image; image.dynamicLibrary = (integer(header, 22, 2) & 0x2000u) != 0;
        const auto directory = [&](unsigned index) -> std::pair<std::uint64_t, std::uint64_t> {
          return index < directoryCount ? std::pair{integer(optional, directoryOffset + index * 8, 4),
              integer(optional, directoryOffset + index * 8 + 4, 4)} : std::pair<std::uint64_t, std::uint64_t>{0, 0};
        };
        const auto [exports, exportBytes] = directory(0);
        if (exports || exportBytes)
        {
          const auto offset = locate(exports, 40);
          std::array<unsigned char, 40> table{};
          std::string name;
          if (!exports || exportBytes < 40 || !offset || !read(base + *offset, table) || !string(integer(table, 12, 4), name))
            return fail("native PE export name metadata is invalid");
          image.exportName = std::move(name);
        }
        for (const auto index : {1u, 13u})
        {
          const auto [rva, count] = directory(index);
          if (!rva && !count) continue;
          const std::uint64_t recordSize = index == 1 ? 20 : 32;
          if (!rva || count < recordSize || count > 16 * 1024 * 1024)
            return fail("native PE import directory extent is invalid");
          bool terminated = false;
          for (std::uint64_t position = 0; position + recordSize <= count; position += recordSize)
          {
            if (position / recordSize > 256) return fail("native PE exceeds its import descriptor budget");
            const auto offset = locate(rva + position, recordSize);
            std::array<unsigned char, 32> table{};
            if (!offset || !read(base + *offset, std::span{table}.first(static_cast<std::size_t>(recordSize))))
              return fail("native PE import descriptor is outside file-backed data");
            if (std::all_of(table.begin(), table.end(), [](unsigned char byte) { return byte == 0; })) { terminated = true; break; }
            if (index == 13 && integer(table, 0, 4) != 1)
              return fail("native PE delay imports require the supported RVA-based descriptor contract");
            std::string name;
            if (!string(integer(table, index == 1 ? 12 : 4, 4), name)) return fail("native PE import name is invalid or excessive");
            if (image.imports.size() >= 256) return fail("native PE exceeds 256 runtime import names");
            image.imports.push_back(std::move(name));
          }
          if (!terminated) return fail("native PE import directory has no bounded terminator");
        }
        result.peImages.push_back(std::move(image));
        return true;
      }
      bool machine(NativeObjectFormat format, std::optional<NativeArchitecture> architecture,
          std::optional<std::uint32_t> width, std::string order,
          std::vector<NativeAppleBuildVersion> appleVersions = {},
          std::vector<NativeAppleLibraryReference> appleLibraries = {}, std::optional<std::uint32_t> appleFileType = {})
      {
        result.machineEvidenceComplete = result.machineEvidenceComplete && architecture.has_value() && width.has_value();
        NativeMachineInfo entry{format, architecture, width, std::move(order), std::move(appleVersions), std::move(appleLibraries), appleFileType};
        if (std::none_of(result.machines.begin(), result.machines.end(), [&](const auto &previous) {
              return previous.format == entry.format && previous.architecture == entry.architecture &&
                  previous.pointerBytes == entry.pointerBytes && previous.byteOrder == entry.byteOrder &&
                  previous.appleBuildVersions == entry.appleBuildVersions && previous.appleLibraries == entry.appleLibraries && previous.appleFileType == entry.appleFileType;
            }))
        {
          if (result.machines.size() >= 256) return fail("native artifact exceeds its machine-variant inspection limit");
          result.machines.push_back(std::move(entry));
        }
        return true;
      }
      bool coff_sections(std::uint64_t base, std::uint64_t length, Bytes header, bool big)
      {
        const auto count = integer(header, big ? 44u : 2u, big ? 4u : 2u);
        const auto table = big ? std::uint64_t{56} : 20 + integer(header, 16, 2);
        if (count > 65536 - coffSections) return fail("native COFF exceeds 65536 section headers");
        coffSections += static_cast<std::size_t>(count);
        if (table > length || count > (length - table) / 40)
          return fail("native COFF section table is truncated");
        const auto tableEnd = table + count * 40;
        std::optional<std::pair<std::uint64_t, std::uint64_t>> strings;
        for (std::uint64_t index = 0; index < count; ++index)
        {
          std::array<unsigned char, 40> section{};
          if (!read(base + table + index * 40, section)) return false;
          auto end = std::find(section.begin(), section.begin() + 8, 0);
          std::string name(reinterpret_cast<const char *>(section.data()), static_cast<std::size_t>(end - section.begin()));
          if (name.starts_with('/'))
          {
            const auto offset = decimal(std::string_view{name}.substr(1));
            if (!offset || *offset < 4) return fail("native COFF indirect section name is invalid");
            if (!strings)
            {
              const auto symbols = integer(header, big ? 48u : 8u, 4);
              const auto symbolCount = integer(header, big ? 52u : 12u, 4);
              const auto position = symbols + symbolCount * (big ? 20u : 18u);
              std::array<unsigned char, 4> sizeBytes{};
              if (!symbols || position < tableEnd || position > length || 4 > length - position ||
                  !read(base + position, sizeBytes)) return fail("native COFF string table is missing or truncated");
              const auto sizeBytesCount = integer(sizeBytes, 0, 4);
              if (sizeBytesCount < 4 || sizeBytesCount > length - position) return fail("native COFF string table extent is invalid");
              strings = std::pair{position, sizeBytesCount};
            }
            if (*offset >= strings->second) return fail("native COFF indirect section name offset is invalid");
            const auto nameBytes = std::min<std::uint64_t>(4097, strings->second - *offset);
            std::vector<unsigned char> text(static_cast<std::size_t>(nameBytes));
            if (!read(base + strings->first + *offset, text)) return false;
            const auto terminator = std::find(text.begin(), text.end(), 0);
            if (terminator == text.begin() || terminator == text.end()) return fail("native COFF indirect section name is empty, excessive or unterminated");
            name.assign(reinterpret_cast<const char *>(text.data()), static_cast<std::size_t>(terminator - text.begin()));
          }
          if (name != ".drectve") continue;
          const auto bytes = integer(section, 16, 4), position = integer(section, 20, 4);
          if (bytes > 1024 * 1024 - coffDirectiveBytes || result.coffLinkerDirectives.size() >= 4096)
            return fail("native COFF directive evidence exceeds its inspection limit");
          if (position > length || bytes > length - position || (bytes && position < tableEnd))
            return fail("native COFF directive section extent is invalid");
          coffDirectiveBytes += static_cast<std::size_t>(bytes);
          std::string text(static_cast<std::size_t>(bytes), '\0');
          if (!read(base + position, {reinterpret_cast<unsigned char *>(text.data()), text.size()})) return false;
          while (!text.empty() && text.back() == '\0') text.pop_back();
          result.coffLinkerDirectives.push_back(std::move(text));
        }
        return true;
      }
      // Bounded structural memory evidence, not instruction validation or a
      // complete WebAssembly ABI/feature checker. Code/data sections are skipped.
      bool wasm_memory(std::uint64_t base, std::uint64_t length)
      {
        struct Cursor
        {
          Reader &owner;
          std::uint64_t position, end, bufferedAt{0};
          std::size_t buffered{0};
          std::array<unsigned char, 4096> buffer{};
          bool byte(unsigned char &value)
          {
            if (position >= end) return owner.fail("WebAssembly metadata is truncated");
            if (!buffered || position < bufferedAt || position - bufferedAt >= buffered)
            {
              bufferedAt = position;
              buffered = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), end - position));
              if (!owner.read(position, std::span{buffer}.first(buffered))) return false;
            }
            value = buffer[static_cast<std::size_t>(position++ - bufferedAt)]; return true;
          }
          bool number(unsigned bits, std::uint64_t &value)
          {
            value = 0;
            for (unsigned shift = 0; shift < bits; shift += 7)
            {
              unsigned char encoded = 0; if (!byte(encoded)) return false;
              const unsigned payload = encoded & 127u;
              if (bits - shift < 7 && payload >= (1u << (bits - shift))) return owner.fail("WebAssembly integer exceeds its encoding width");
              value |= static_cast<std::uint64_t>(payload) << shift;
              if (!(encoded & 128u)) return true;
            }
            return owner.fail("WebAssembly integer encoding is unterminated");
          }
          bool name()
          {
            std::uint64_t nameBytes = 0;
            if (!number(32, nameBytes)) return false;
            if (nameBytes > 4096 || nameBytes > end - position) return owner.fail("WebAssembly import name exceeds its bounded metadata extent");
            position += nameBytes; return true;
          }
          bool type()
          {
            unsigned char value = 0; if (!byte(value)) return false;
            if ((value >= 0x7b && value <= 0x7f) || value == 0x70 || value == 0x6f) return true;
            return owner.fail("unsupported WebAssembly import value/reference type");
          }
          bool limits(unsigned &models, bool memory)
          {
            unsigned char flags = 0; if (!byte(flags)) return false;
            if (flags > 7 || ((flags & 2u) && !(flags & 1u))) return owner.fail("unsupported or invalid WebAssembly memory/table limits");
            std::uint64_t minimum = 0, maximum = 0;
            if (!number(flags & 4u ? 64u : 32u, minimum) || ((flags & 1u) && !number(flags & 4u ? 64u : 32u, maximum))) return false;
            if ((flags & 1u) && maximum < minimum) return owner.fail("WebAssembly memory/table maximum precedes its minimum");
            if (memory) models |= flags & 4u ? 2u : 1u;
            return true;
          }
        };
        Cursor cursor{*this, base + 8, base + length};
        const auto fileEnd = cursor.end;
        unsigned models = 0;
        bool imported = false, defined = false;
        for (unsigned sections = 0; cursor.position < fileEnd; ++sections)
        {
          if (sections >= 65536) return fail("WebAssembly exceeds its metadata section limit");
          unsigned char id = 0; std::uint64_t sectionBytes = 0;
          if (!cursor.byte(id) || !cursor.number(32, sectionBytes)) return false;
          if (sectionBytes > fileEnd - cursor.position) return fail("WebAssembly section extent is truncated");
          const auto sectionEnd = cursor.position + sectionBytes;
          cursor.end = sectionEnd;
          if (id == 2 || id == 5)
          {
            if ((id == 2 && imported) || (id == 5 && defined)) return fail("WebAssembly repeats memory/import metadata");
            if (id == 2) imported = true; else defined = true;
            std::uint64_t entries = 0;
            if (!cursor.number(32, entries)) return false;
            if (entries > 65536) return fail("WebAssembly exceeds its memory/import metadata limit");
            for (std::uint64_t index = 0; index < entries; ++index)
            {
              if (id == 5) { if (!cursor.limits(models, true)) return false; continue; }
              if (!cursor.name() || !cursor.name()) return false;
              unsigned char kind = 0; std::uint64_t ignored = 0;
              if (!cursor.byte(kind)) return false;
              if (kind == 0) { if (!cursor.number(32, ignored)) return false; }
              else if (kind == 1) { if (!cursor.type() || !cursor.limits(models, false)) return false; }
              else if (kind == 2) { if (!cursor.limits(models, true)) return false; }
              else if (kind == 3)
              {
                unsigned char mutable_ = 0;
                if (!cursor.type() || !cursor.byte(mutable_)) return false;
                if (mutable_ > 1) return fail("invalid WebAssembly imported global mutability");
              }
              else if (kind == 4)
              {
                unsigned char attribute = 0;
                if (!cursor.byte(attribute) || !cursor.number(32, ignored)) return false;
                if (attribute) return fail("unsupported WebAssembly imported tag attribute");
              }
              else return fail("unsupported WebAssembly import descriptor");
            }
            if (cursor.position != sectionEnd) return fail("WebAssembly memory/import metadata has trailing bytes");
          }
          cursor.position = sectionEnd; cursor.end = fileEnd;
        }
        // No memory, or mixed memory models, cannot establish one C/C++ pointer
        // ABI. Never infer a width from the WebAssembly magic or a feature name.
        const auto architecture = models == 1 ? std::optional{NativeArchitecture::wasm32} :
            models == 2 ? std::optional{NativeArchitecture::wasm64} : std::nullopt;
        return machine(NativeObjectFormat::wasm, architecture,
            architecture ? std::optional{machine_width(*architecture)} : std::nullopt, "little");
      }
      bool inspect(std::uint64_t base, std::uint64_t length, unsigned depth)
      {
        if (depth > 3) return fail("native artifact nesting exceeds its inspection limit");
        if (length < 8) return fail("native artifact header is truncated");
        std::array<unsigned char, 64> data{};
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(length, data.size()));
        if (!read(base, std::span{data}.first(count))) return false;
        const Bytes bytes{data.data(), count};
        const std::string_view magic{reinterpret_cast<const char *>(data.data()), 8};
        if (magic == "!<thin>\n") return fail("thin archive imports require an explicit member input closure and are not supported");
        if (magic == "!<arch>\n")
        {
          if (depth != 0 && !(depth == 1 && result.universal)) return fail("nested archives are not supported as native link inputs");
          result.archive = true; std::uint64_t offset = 8;
          while (offset < length)
          {
            if (++members > 65536) return fail("native archive exceeds 65536 members");
            std::array<unsigned char, 60> header{};
            if (length - offset < header.size() || !read(base + offset, header)) return fail("native archive member header is truncated");
            const std::string_view text{reinterpret_cast<const char *>(header.data()), header.size()};
            const auto memberSize = decimal(text.substr(48, 10));
            if (text.substr(58) != "`\n" || !memberSize || *memberSize > length - offset - 60)
              return fail("native archive member has an invalid length or header");
            auto name = text.substr(0, 16);
            while (!name.empty() && name.back() == ' ') name.remove_suffix(1);
            auto content = base + offset + 60; auto contentSize = *memberSize;
            std::string extendedName;
            if (name.starts_with("#1/"))
            {
              const auto nameSize = decimal(name.substr(3));
              if (!nameSize || *nameSize > contentSize || *nameSize > 4096)
                return fail("native archive extended member name is invalid");
              extendedName.resize(static_cast<std::size_t>(*nameSize));
              if (!read(content, {reinterpret_cast<unsigned char *>(extendedName.data()), extendedName.size()})) return false;
              while (!extendedName.empty() && extendedName.back() == '\0') extendedName.pop_back();
              name = extendedName; content += *nameSize; contentSize -= *nameSize;
            }
            const bool index = name == "/" || name == "//" || name == "/SYM64/" || name == "__.SYMDEF" ||
                name == "__.SYMDEF SORTED" || name == "__.SYMDEF_64" || name == "__.SYMDEF_64 SORTED";
            if (!index && !inspect(content, contentSize, depth + 1)) return false;
            offset += 60 + *memberSize;
            if (offset & 1)
            {
              if (offset == length) return fail("native archive member padding is missing");
              ++offset;
            }
          }
          return true;
        }
        if (data[0] == 0x7f && data[1] == 'E' && data[2] == 'L' && data[3] == 'F')
        {
          if ((data[4] != 1 && data[4] != 2) || (data[5] != 1 && data[5] != 2) || data[6] != 1 ||
              length < (data[4] == 1 ? 52u : 64u)) return fail("native ELF header is invalid or truncated");
          return machine(NativeObjectFormat::elf, detail::elf_architecture(integer(bytes, 18, 2, data[5] == 1)),
              data[4] == 1 ? 4u : 8u, data[5] == 1 ? "little" : "big");
        }
        if (integer(bytes, 0, 4) == 0x6d736100)
        {
          if (integer(bytes, 4, 4) != 1) return fail("unsupported WebAssembly binary version");
          return wasm_memory(base, length);
        }
        if (integer(bytes, 0, 4) == 0xdec04342 || integer(bytes, 0, 4) == 0x0b17c0de)
          return machine(NativeObjectFormat::llvm_bitcode, std::nullopt, std::nullopt, {});
        const auto magic32 = integer(bytes, 0, 4);
        if (magic32 == 0xfeedface || magic32 == 0xfeedfacf || magic32 == 0xcefaedfe || magic32 == 0xcffaedfe)
        {
          const bool little = magic32 == 0xfeedface || magic32 == 0xfeedfacf;
          const bool wide = magic32 == 0xfeedfacf || magic32 == 0xcffaedfe;
          const std::uint64_t headerSize = wide ? 32u : 28u;
          if (length < headerSize) return fail("native Mach-O header is truncated");
          const auto commands = integer(bytes, 16, 4, little), commandBytes = integer(bytes, 20, 4, little);
          if (commands > 65536 || commandBytes > length - headerSize || commands > commandBytes / 8)
            return fail("native Mach-O load command table is invalid");
          std::vector<NativeAppleBuildVersion> versions;
          std::vector<NativeAppleLibraryReference> libraries;
          std::uint64_t cursor = headerSize;
          for (std::uint64_t index = 0; index < commands; ++index)
          {
            std::array<unsigned char, 24> command{};
            if (cursor > headerSize + commandBytes || 8 > headerSize + commandBytes - cursor ||
                !read(base + cursor, std::span{command}.first(8))) return fail("native Mach-O load command is truncated");
            const auto kind = integer(command, 0, 4, little), commandSize = integer(command, 4, 4, little);
            if (commandSize < 8 || commandSize % (wide ? 8u : 4u) || commandSize > headerSize + commandBytes - cursor)
              return fail("native Mach-O load command size is invalid");
            std::optional<NativeAppleBuildVersion> version;
            const auto baseKind = kind & 0x7fffffffu;
            if (baseKind == 0xc || baseKind == 0xd || baseKind == 0x18 || baseKind == 0x1f ||
                baseKind == 0x23 || baseKind == 0x20 || baseKind == 0x1c)
            {
              const auto prefix = baseKind == 0x1c ? 12u : 24u;
              if (libraries.size() >= 256 || commandSize < prefix ||
                  !read(base + cursor + 8, std::span{command}.subspan(8, prefix - 8)))
                return fail("native Mach-O library/path command is truncated or exceeds its limit");
              const auto offset = integer(command, 8, 4, little);
              if (offset < prefix || offset >= commandSize) return fail("native Mach-O library/path name offset is invalid");
              std::array<unsigned char, 4097> name{};
              const auto nameBytes = static_cast<std::size_t>(std::min<std::uint64_t>(name.size(), commandSize - offset));
              if (!read(base + cursor + offset, std::span{name}.first(nameBytes))) return false;
              const auto end = std::find(name.begin(), name.begin() + static_cast<std::ptrdiff_t>(nameBytes), 0);
              if (end == name.begin() || end == name.begin() + static_cast<std::ptrdiff_t>(nameBytes) ||
                  std::any_of(name.begin(), end, [](unsigned char value) { return value < 32 || value == 127; }))
                return fail("native Mach-O library/path name is empty, unterminated or invalid");
              const auto libraryKind = baseKind == 0xd ? NativeAppleLibraryKind::identity :
                  baseKind == 0x18 ? NativeAppleLibraryKind::weak : baseKind == 0x1f ? NativeAppleLibraryKind::reexport :
                  baseKind == 0x23 ? NativeAppleLibraryKind::upward : baseKind == 0x20 ? NativeAppleLibraryKind::lazy :
                  baseKind == 0x1c ? NativeAppleLibraryKind::rpath : NativeAppleLibraryKind::load;
              libraries.push_back({libraryKind, std::string{name.begin(), end}});
            }
            if (kind == 0x32) // LC_BUILD_VERSION
            {
              if (commandSize < 24 || !read(base + cursor + 8, std::span{command}.subspan(8, 16)))
                return fail("native Mach-O build-version command is truncated");
              const auto tools = integer(command, 20, 4, little);
              if (tools > (commandSize - 24) / 8 || 24 + tools * 8 != commandSize)
                return fail("native Mach-O build-version tool table is invalid");
              version = NativeAppleBuildVersion{static_cast<std::uint32_t>(integer(command, 8, 4, little)),
                  static_cast<std::uint32_t>(integer(command, 12, 4, little)), static_cast<std::uint32_t>(integer(command, 16, 4, little))};
            }
            else if (kind == 0x24 || kind == 0x25 || kind == 0x2f || kind == 0x30)
            {
              if (commandSize != 16 || !read(base + cursor + 8, std::span{command}.subspan(8, 8)))
                return fail("native Mach-O minimum-version command is invalid");
              version = NativeAppleBuildVersion{kind == 0x24 ? 1u : kind == 0x25 ? 2u : kind == 0x2f ? 3u : 4u,
                  static_cast<std::uint32_t>(integer(command, 8, 4, little)), static_cast<std::uint32_t>(integer(command, 12, 4, little))};
            }
            if (version)
            {
              const auto previous = std::find_if(versions.begin(), versions.end(),
                  [&](const auto &entry) { return entry.platform == version->platform; });
              if (previous != versions.end() && *previous != *version)
                return fail("native Mach-O has conflicting platform version commands");
              if (previous == versions.end())
              {
                if (versions.size() >= 32) return fail("native Mach-O exceeds its platform inspection limit");
                versions.push_back(*version);
              }
            }
            cursor += commandSize;
          }
          if (cursor != headerSize + commandBytes) return fail("native Mach-O load command count does not cover its table");
          if (versions.size() > 1)
          {
            if ((integer(bytes, 24, 4, little) & 0x08000000) == 0)
              return fail("native Mach-O declares multiple platforms without simulator support");
            for (const auto &version : versions)
              if (version.platform != 1 && version.platform != 6 && version.platform != 7 && version.platform != 8 && version.platform != 9)
                return fail("native Mach-O simulator-support platform is incompatible");
          }
          return machine(NativeObjectFormat::macho, macho_arch(integer(bytes, 4, 4, little)), wide ? 8u : 4u,
              little ? "little" : "big", std::move(versions), std::move(libraries), static_cast<std::uint32_t>(integer(bytes, 12, 4, little)));
        }
        if (magic32 == 0xbebafeca || magic32 == 0xbfbafeca || magic32 == 0xcafebabe || magic32 == 0xcafebabf)
        {
          if (depth != 0) return fail("nested universal Mach-O containers are unsupported");
          result.universal = true;
          const bool little = magic32 == 0xcafebabe || magic32 == 0xcafebabf;
          const bool wide = magic32 == 0xbfbafeca || magic32 == 0xcafebabf;
          const auto slices = integer(bytes, 4, 4, little);
          const std::uint64_t entrySize = wide ? 32 : 20;
          if (!slices || slices > 64 || slices > (length - 8) / entrySize) return fail("native universal Mach-O slice table is invalid");
          for (std::uint64_t index = 0; index < slices; ++index)
          {
            std::array<unsigned char, 32> entry{};
            if (!read(base + 8 + index * entrySize, std::span{entry}.first(static_cast<std::size_t>(entrySize)))) return false;
            const auto offset = integer(entry, 8, wide ? 8 : 4, little);
            const auto sliceSize = integer(entry, wide ? 16 : 12, wide ? 8 : 4, little);
            if (offset < 8 + slices * entrySize || offset > length || sliceSize > length - offset)
              return fail("native universal Mach-O slice is outside its container");
            std::array<unsigned char, 8> slice{};
            if (sliceSize < slice.size() || !read(base + offset, slice)) return fail("native universal Mach-O slice is truncated");
            const auto sliceMagic = integer(slice, 0, 4);
            const bool sliceLittle = sliceMagic == 0xfeedface || sliceMagic == 0xfeedfacf;
            const bool sliceMacho = sliceLittle || sliceMagic == 0xcefaedfe || sliceMagic == 0xcffaedfe;
            if (sliceMacho && integer(slice, 4, 4, sliceLittle) != integer(entry, 0, 4, little))
              return fail("native universal Mach-O slice contradicts its declared CPU");
            auto previousMachines = std::move(result.machines);
            result.machines.clear();
            if (!inspect(base + offset, sliceSize, depth + 1)) return false;
            for (const auto &member : result.machines)
              if (member.format != NativeObjectFormat::macho ||
                  member.architecture != macho_arch(integer(entry, 0, 4, little)))
                return fail("native universal Mach-O member contradicts its declared CPU");
            auto sliceMachines = std::move(result.machines); result.machines = std::move(previousMachines);
            for (const auto &member : sliceMachines)
              if (!machine(member.format, member.architecture, member.pointerBytes, member.byteOrder, member.appleBuildVersions, member.appleLibraries, member.appleFileType)) return false;
          }
          return true;
        }
        if (data[0] == 'M' && data[1] == 'Z')
        {
          if (length < 64) return fail("native PE DOS header is truncated");
          const auto pe = integer(bytes, 60, 4);
          std::array<unsigned char, 26> header{};
          if (pe > length || header.size() > length - pe || !read(base + pe, header)) return fail("native PE header offset is invalid");
          if (integer(header, 0, 4) != 0x4550) return fail("native PE signature is invalid");
          const auto optionalMagic = integer(header, 24, 2);
          if (optionalMagic != 0x10b && optionalMagic != 0x20b) return fail("native PE optional header is unsupported");
          const auto optionalSize = integer(header, 20, 2);
          if (optionalSize < (optionalMagic == 0x20b ? 112u : 96u) || optionalSize > length - pe - 24)
            return fail("native PE optional header is truncated");
          return pe_runtime(base, length, pe, header, optionalSize) &&
              machine(NativeObjectFormat::pe, coff_arch(integer(header, 4, 2)), optionalMagic == 0x20b ? 8u : 4u, "little");
        }
        if (integer(bytes, 0, 2) == 0 && integer(bytes, 2, 2) == 0xffff)
        {
          const auto version = integer(bytes, 4, 2);
          if ((version != 0 && version != 2) || length < (version == 2 ? 56u : 20u))
            return fail("native COFF anonymous header is unsupported or truncated");
          if (version == 2)
          {
            constexpr std::array<unsigned char, 16> identifier{
                0xc7, 0xa1, 0xba, 0xd1, 0xee, 0xba, 0xa9, 0x4b, 0xaf, 0x20, 0xfa, 0xf6, 0x6a, 0xa4, 0xdc, 0xb8};
            if (!std::equal(identifier.begin(), identifier.end(), data.begin() + 12))
              return fail("native COFF bigobj identifier is invalid");
            if (!coff_sections(base, length, bytes, true)) return false;
          }
          else
          {
            const auto stringBytes = integer(bytes, 12, 4), flags = integer(bytes, 18, 2);
            const auto nameType = (flags >> 2) & 7u;
            if (stringBytes != length - 20 || stringBytes > 3 * 4097 || (flags & ~std::uint64_t{31}) ||
                (flags & 3u) == 3 || nameType > 4)
              return fail("native COFF short import has invalid strings or type flags");
            std::vector<unsigned char> strings(static_cast<std::size_t>(stringBytes));
            if (!read(base + 20, strings)) return false;
            std::vector<std::string> names;
            for (std::size_t offset = 0; offset < strings.size();)
            {
              const auto end = std::find(strings.begin() + static_cast<std::ptrdiff_t>(offset), strings.end(), 0);
              const auto nameBytes = static_cast<std::size_t>(end - (strings.begin() + static_cast<std::ptrdiff_t>(offset)));
              if (end == strings.end() || !nameBytes || nameBytes > 4096 || names.size() >= 3)
                return fail("native COFF short import has missing, excessive or unterminated names");
              names.emplace_back(reinterpret_cast<const char *>(strings.data() + offset), nameBytes);
              offset += nameBytes + 1;
            }
            if (names.size() != (nameType == 4 ? 3u : 2u))
              return fail("native COFF short import has an incompatible name count");
            if (std::find(result.coffImportLibraries.begin(), result.coffImportLibraries.end(), names[1]) == result.coffImportLibraries.end())
            {
              if (result.coffImportLibraries.size() >= 256) return fail("native COFF imports exceed 256 DLL names");
              result.coffImportLibraries.push_back(std::move(names[1]));
            }
          }
          const auto architecture = coff_arch(integer(bytes, 6, 2));
          return machine(NativeObjectFormat::coff, architecture,
              architecture ? std::optional{machine_width(*architecture)} : std::nullopt, "little");
        }
        const auto architecture = coff_arch(integer(bytes, 0, 2));
        if (architecture && length >= 20 && integer(bytes, 2, 2) != 0)
          return coff_sections(base, length, bytes, false) &&
              machine(NativeObjectFormat::coff, architecture, machine_width(*architecture), "little");
        return fail("native artifact has an unrecognized machine format");
      }
    };
  }
  NativeArtifactInfo inspect_native_artifact(const std::filesystem::path &path)
  {
    Reader reader(path);
    if (reader.result.valid() && !reader.inspect(0, reader.size, 0) && reader.result.issue.empty())
      reader.result.issue = "native artifact metadata could not be inspected completely";
    if (reader.result.machines.empty()) reader.result.machineEvidenceComplete = false;
    return std::move(reader.result);
  }
  std::string native_artifact_target_issue(const NativeArtifactInfo &info, const NativeSourcePlatform &platform, bool requireArchive)
  {
    if (!info.valid()) return info.issue;
    if (requireArchive && !info.archive) return "imported static library must be a self-contained archive";
    if (requireArchive && !info.coffImportLibraries.empty())
      return "COFF import library requires an explicit shared-library and runtime contract, not a static import";
    if (!platform.operatingSystem || !platform.architecture || to_string(*platform.operatingSystem) == "unknown" ||
        to_string(*platform.architecture) == "unknown") return "native artifact target facts are incomplete";
    const bool universal = info.universal;
    bool selectedSlice = false;
    for (const auto &entry : info.machines)
    {
      if (universal && entry.architecture != platform.architecture) continue;
      selectedSlice = true;
      if (platform.operatingSystem == NativeOperatingSystem::macos && entry.format == NativeObjectFormat::macho &&
          !entry.appleBuildVersions.empty() &&
          std::none_of(entry.appleBuildVersions.begin(), entry.appleBuildVersions.end(),
              [](const auto &version) { return version.platform == 1; }))
        return "Mach-O platform metadata is incompatible with the selected macOS target";
      const bool compatible = entry.format == NativeObjectFormat::llvm_bitcode ||
          ((platform.operatingSystem == NativeOperatingSystem::linux_ || platform.operatingSystem == NativeOperatingSystem::android) && entry.format == NativeObjectFormat::elf) ||
          (platform.operatingSystem == NativeOperatingSystem::windows && (entry.format == NativeObjectFormat::coff || entry.format == NativeObjectFormat::pe)) ||
          (platform.operatingSystem == NativeOperatingSystem::macos && entry.format == NativeObjectFormat::macho) ||
          (platform.operatingSystem == NativeOperatingSystem::wasi && entry.format == NativeObjectFormat::wasm);
      if (!compatible) return "native artifact format is incompatible with the selected target OS";
      if (!entry.architecture && entry.format != NativeObjectFormat::llvm_bitcode && entry.format != NativeObjectFormat::wasm)
        return "native artifact architecture cannot be established for the selected target";
      if (entry.architecture && entry.architecture != platform.architecture)
        return "native artifact architecture is incompatible with the selected target";
      if (entry.pointerBytes && *entry.pointerBytes != machine_width(*platform.architecture))
        return "native artifact machine width is incompatible with the selected target";
    }
    if (universal && !selectedSlice) return "native universal artifact has no slice for the selected target";
    return {};
  }
}
