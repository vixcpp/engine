#include <vix/engine/NativeLinkOptions.hpp>
#include <algorithm>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <charconv>
#include <cstdint>

namespace vix::engine
{
  namespace
  {
    bool one_of(std::string_view value, std::initializer_list<std::string_view> values)
    { return std::find(values.begin(), values.end(), value) != values.end(); }

    std::optional<NativeLinkOptionIssue> issue(std::size_t argument)
    {
      return NativeLinkOptionIssue{argument,
          "unsupported or untracked native link option at argument " +
          std::to_string(argument + 1) +
          "; declare file and library inputs as native targets instead of raw flags"};
    }
  }

  std::optional<NativeLinkOptionIssue> validate_msvc_native_link_options(const std::vector<std::string> &arguments)
  {
    const auto rejected = [](std::size_t index) {
      return NativeLinkOptionIssue{index, "unsupported or untracked MSVC link option at argument " + std::to_string(index + 1) +
          "; declare native library inputs and use Engine profiles/emission for output controls"};
    };
    if (arguments.size() > 4096) return rejected(4096);
    const auto decimal = [](std::string_view value, std::uint32_t maximum) {
      std::uint32_t number = 0;
      const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
      return !value.empty() && parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && number <= maximum;
    };
    std::size_t bytes = 0;
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
      const auto &argument = arguments[index];
      if (argument.empty() || argument.size() > 1024 * 1024 - bytes ||
          std::any_of(argument.begin(), argument.end(), [](unsigned char value) { return value < 32 || value == 127; })) return rejected(index);
      bytes += argument.size();
      std::string option = argument;
      if (option.front() == '-') option.front() = '/';
      for (auto &value : option) if (value >= 'a' && value <= 'z') value = static_cast<char>(value - 'a' + 'A');
      if (one_of(option, {"/NOLOGO", "/WX", "/WX:NO", "/INCREMENTAL:NO", "/DYNAMICBASE", "/DYNAMICBASE:NO",
          "/NXCOMPAT", "/NXCOMPAT:NO", "/HIGHENTROPYVA", "/HIGHENTROPYVA:NO", "/FIXED", "/FIXED:NO",
          "/LARGEADDRESSAWARE", "/LARGEADDRESSAWARE:NO", "/NODEFAULTLIB", "/INFERASANLIBS", "/INFERASANLIBS:NO"})) continue;
      if (option.starts_with("/NODEFAULTLIB:") && option.size() > 14 &&
          option.find_first_of("/\\\"", 14) == option.npos) continue;
      if (option.starts_with("/OPT:"))
      {
        std::string_view remaining{option}; remaining.remove_prefix(5);
        bool valid = !remaining.empty();
        while (valid)
        {
          const auto comma = remaining.find(','); const auto part = remaining.substr(0, comma);
          valid = one_of(part, {"REF", "NOREF", "ICF", "NOICF", "LBR", "NOLBR"}) ||
              (part.starts_with("ICF=") && decimal(part.substr(4), 0xffffffffu));
          if (comma == remaining.npos) break;
          remaining.remove_prefix(comma + 1);
        }
        if (valid) continue;
      }
      if (option.starts_with("/WX:") && option.size() > 4)
      {
        std::string_view remaining{option}; remaining.remove_prefix(4);
        bool valid = true;
        while (valid)
        {
          const auto comma = remaining.find(','); const auto part = remaining.substr(0, comma);
          valid = part.size() == 4 && part.front() == '4' && decimal(part, 4999);
          if (comma == remaining.npos) break;
          remaining.remove_prefix(comma + 1);
        }
        if (valid) continue;
      }
      if (option.starts_with("/SUBSYSTEM:"))
      {
        auto remaining = std::string_view{option}.substr(11);
        const auto comma = remaining.find(','); const auto name = remaining.substr(0, comma);
        if (name == "CONSOLE" || name == "WINDOWS")
        {
          if (comma == remaining.npos) continue;
          remaining.remove_prefix(comma + 1);
          const auto dot = remaining.find('.');
          if (decimal(remaining.substr(0, dot), 65535) &&
              (dot == remaining.npos || decimal(remaining.substr(dot + 1), 65535))) continue;
        }
      }
      return rejected(index);
    }
    return std::nullopt;
  }

  std::optional<NativeLinkOptionIssue> validate_gnu_native_link_options(
      const std::vector<std::string> &arguments)
  {
    // Drivers and linkers expand response files before interpreting option
    // operands, including operands that would otherwise be scalar data.
    for (std::size_t index = 0; index < arguments.size(); ++index)
      if (arguments[index].starts_with('@')) return issue(index);
    std::vector<std::pair<std::string_view, std::size_t>> linker;
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
      const std::string_view value = arguments[index];
      if (value.empty() || value.find('\0') != value.npos) return issue(index);
      if (value.starts_with("-Wl,"))
      {
        auto remaining = value.substr(4);
        while (true)
        {
          const auto comma = remaining.find(',');
          const auto part = remaining.substr(0, comma);
          if (part.empty() || part.starts_with('@')) return issue(index);
          linker.emplace_back(part, index);
          if (comma == remaining.npos) break;
          remaining.remove_prefix(comma + 1);
        }
      }
      else if (value == "-Xlinker")
      {
        if (index + 1 == arguments.size() || arguments[index + 1].empty() ||
            arguments[index + 1].find('\0') != std::string::npos) return issue(index);
        linker.emplace_back(arguments[index + 1], index);
        ++index;
      }
      else if (value == "-B")
      {
        // Tool search is part of effective compiler/linker identification.
        if (index + 1 == arguments.size() || arguments[index + 1].empty() ||
            arguments[index + 1].find('\0') != std::string::npos) return issue(index);
        ++index;
      }
      else if ((value.starts_with("-B") && value.size() > 2) ||
          (value.starts_with("-fuse-ld=") && value.size() > 9) ||
          value.starts_with("-fsanitize=") || value.starts_with("-fno-sanitize="))
      {
        // Sanitizer selections are validated separately against the mode.
      }
      else if (one_of(value, {"-pthread", "-static", "-static-pie", "-pie", "-no-pie", "-rdynamic", "-s",
          "-static-libstdc++", "-static-libgcc", "-shared-libgcc", "-static-libasan", "-static-libtsan",
          "-static-libubsan", "-nostdlib", "-nodefaultlibs", "-nostartfiles", "-nostdlib++",
          "-flto", "-fno-lto", "-fuse-linker-plugin", "-fno-use-linker-plugin",
          "-g", "-g0", "-g1", "-g2", "-g3", "-gdwarf-2", "-gdwarf-3", "-gdwarf-4", "-gdwarf-5",
          "-O0", "-O1", "-O2", "-O3", "-Os", "-Og", "-Oz", "-Ofast"}))
      {
      }
      else if (value.starts_with("-flto=") && (one_of(value.substr(6), {"auto", "jobserver", "thin", "full"}) ||
          (!value.substr(6).empty() && std::all_of(value.begin() + 6, value.end(), [](char c) { return c >= '0' && c <= '9'; }))))
      {
      }
      else if (one_of(value, {"-u", "-e", "-z"}))
      {
        if (index + 1 == arguments.size() || arguments[index + 1].empty() ||
            arguments[index + 1].find('\0') != std::string::npos) return issue(index);
        ++index;
      }
      else return issue(index);
    }
    for (const auto &[value, original] : linker)
      if (value.starts_with('@')) return issue(original);
    for (std::size_t index = 0; index < linker.size(); ++index)
    {
      const auto [value, original] = linker[index];
      if (one_of(value, {"--as-needed", "--no-as-needed", "--gc-sections", "--no-gc-sections", "--eh-frame-hdr",
          "--no-eh-frame-hdr", "--export-dynamic", "--no-export-dynamic", "-E", "-s", "-S", "--strip-all", "--strip-debug",
          "--enable-new-dtags", "--disable-new-dtags", "--fatal-warnings", "--no-fatal-warnings",
          "--warn-common", "--no-warn-common", "--warn-unresolved-symbols", "--error-unresolved-symbols",
          "--no-undefined", "--allow-shlib-undefined", "--no-allow-shlib-undefined", "--build-id",
          "-O0", "-O1", "-O2", "-O3", "--relax", "--no-relax",
          "--start-group", "--end-group", "-(", "-)", "--whole-archive", "--no-whole-archive",
          "--push-state", "--pop-state", "-Bstatic", "-Bdynamic", "-static", "-pie", "--pie", "--no-pie",
          "-fixup_chains", "-no_fixup_chains", "-search_paths_first", "-search_dylibs_first"})) continue;
      if (one_of(value, {"-u", "--undefined", "-e", "--entry", "-z", "--defsym"}))
      {
        if (index + 1 == linker.size() || linker[index + 1].first.empty()) return issue(original);
        ++index;
        continue;
      }
      const auto equal = value.find('=');
      if (equal != value.npos && equal + 1 != value.size() && one_of(value.substr(0, equal),
          {"--build-id", "--hash-style", "--compress-debug-sections", "--sort-section", "--icf", "--orphan-handling",
           "--undefined", "--entry", "--defsym", "--exclude-libs"})) continue;
      return issue(original);
    }
    return std::nullopt;
  }
}
