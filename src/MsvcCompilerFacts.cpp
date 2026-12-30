#include "MsvcCompilerFacts.hpp"
#include <charconv>
#include <map>

namespace vix::engine::native::detail
{
  std::string msvc_compiler_probe_source(NativeLanguage language, NativeToolchainProbeMode mode)
  {
    if ((language != NativeLanguage::c && language != NativeLanguage::cxx) ||
        (mode != NativeToolchainProbeMode::standard_library && mode != NativeToolchainProbeMode::compiler_only)) return {};
    std::string source;
    if (mode == NativeToolchainProbeMode::standard_library)
      source = language == NativeLanguage::c ? "#include <stddef.h>\n#include <windows.h>\n" : "#include <string>\n#include <windows.h>\n";
    source += R"VIX(
#if !defined(_MSC_VER) || !defined(_MSC_FULL_VER) || !defined(_WIN32)
#error Vix requires observed MSVC-compatible Windows compiler facts
#endif
#if defined(_M_ARM64EC) || (defined(_M_IX86) + defined(_M_X64) + defined(_M_ARM64)) != 1
#error Vix requires one supported conventional Windows machine architecture
#endif
#define VIX_NATIVE_STRING_INNER(value) #value
#define VIX_NATIVE_STRING(value) VIX_NATIVE_STRING_INNER(value)
#define VIX_NATIVE_FACT(name, value) __pragma(message("VIX_NATIVE_MSVC_FACT:" name "=" VIX_NATIVE_STRING(value)))
VIX_NATIVE_FACT("msc", _MSC_VER)
VIX_NATIVE_FACT("version", _MSC_FULL_VER)
#if defined(__clang__)
VIX_NATIVE_FACT("vendor", clang)
VIX_NATIVE_FACT("vendor-major", __clang_major__)
VIX_NATIVE_FACT("vendor-minor", __clang_minor__)
VIX_NATIVE_FACT("vendor-patch", __clang_patchlevel__)
#else
VIX_NATIVE_FACT("vendor", msvc)
VIX_NATIVE_FACT("vendor-major", 0)
VIX_NATIVE_FACT("vendor-minor", 0)
VIX_NATIVE_FACT("vendor-patch", 0)
#endif
#if defined(_M_X64)
#define VIX_NATIVE_POINTER_BYTES 8
VIX_NATIVE_FACT("architecture", x86_64)
#elif defined(_M_ARM64)
#define VIX_NATIVE_POINTER_BYTES 8
VIX_NATIVE_FACT("architecture", aarch64)
#else
#define VIX_NATIVE_POINTER_BYTES 4
VIX_NATIVE_FACT("architecture", i686)
#endif
VIX_NATIVE_FACT("pointer", VIX_NATIVE_POINTER_BYTES)
VIX_NATIVE_FACT("long", 4)
VIX_NATIVE_FACT("bits", 8)
VIX_NATIVE_FACT("order", little)
#if defined(_MSVC_STL_VERSION)
VIX_NATIVE_FACT("stl", _MSVC_STL_VERSION)
#else
VIX_NATIVE_FACT("stl", 0)
#endif
#if defined(_MSVC_STL_UPDATE)
VIX_NATIVE_FACT("stl-update", _MSVC_STL_UPDATE)
#else
VIX_NATIVE_FACT("stl-update", 0)
#endif
#if defined(_DLL)
VIX_NATIVE_FACT("dynamic-crt", 1)
#else
VIX_NATIVE_FACT("dynamic-crt", 0)
#endif
#if defined(_DEBUG)
VIX_NATIVE_FACT("debug-crt", 1)
#else
VIX_NATIVE_FACT("debug-crt", 0)
#endif
#if defined(_WIN32_WINNT)
VIX_NATIVE_FACT("windows-minimum", _WIN32_WINNT)
#else
VIX_NATIVE_FACT("windows-minimum", 0)
#endif
#if defined(__cplusplus)
VIX_NATIVE_FACT("language", cxx)
#if defined(_MSVC_LANG)
VIX_NATIVE_FACT("language-level", _MSVC_LANG)
#else
VIX_NATIVE_FACT("language-level", __cplusplus)
#endif
template<class T> concept vix_native_cxx20_probe = requires { sizeof(T); };
static_assert(vix_native_cxx20_probe<int>, "Vix requires effective C++20 language support");
static_assert(sizeof(void *) == VIX_NATIVE_POINTER_BYTES && sizeof(long) == 4 && (unsigned char)~0u == 255,
              "Vix conventional Windows data model disagrees with compiler facts");
#else
VIX_NATIVE_FACT("language", c)
#if defined(__STDC_VERSION__)
VIX_NATIVE_FACT("language-level", __STDC_VERSION__)
#else
VIX_NATIVE_FACT("language-level", 0)
#endif
_Static_assert(sizeof(void *) == VIX_NATIVE_POINTER_BYTES && sizeof(long) == 4 && (unsigned char)~0u == 255,
               "Vix conventional Windows data model disagrees with compiler facts");
#endif
int vix_native_compiler_metadata_probe(void) { return 0; }
)VIX";
    return source;
  }

  std::optional<MsvcCompilerFacts> parse_msvc_compiler_facts(std::string_view evidence,
      NativeLanguage language, NativeToolchainProbeMode mode)
  {
    if (evidence.size() > 1024 * 1024 || (language != NativeLanguage::c && language != NativeLanguage::cxx) ||
        (mode != NativeToolchainProbeMode::standard_library && mode != NativeToolchainProbeMode::compiler_only)) return std::nullopt;
    constexpr std::string_view marker{"VIX_NATIVE_MSVC_FACT:"};
    std::map<std::string, std::string> values;
    for (std::size_t offset = 0; offset < evidence.size();)
    {
      const auto end = evidence.find('\n', offset);
      auto line = evidence.substr(offset, end == evidence.npos ? evidence.size() - offset : end - offset);
      if (line.ends_with('\r')) line.remove_suffix(1);
      if (line.size() > 16384) return std::nullopt;
      const auto position = line.find(marker);
      if (position != line.npos)
      {
        const auto prefix = line.substr(0, position);
        // Ignore source excerpts and macro-expansion notes. Clang-cl emits a
        // warning prefix; cl emits the message directly. Neither is a shell.
        if (prefix.empty() || prefix.ends_with(": warning: ") || prefix.ends_with(": note: "))
        {
          auto field = line.substr(position + marker.size());
          const auto suffix = field.find(" [-W#pragma-messages]");
          if (suffix != field.npos)
          { if (field.substr(suffix) != " [-W#pragma-messages]") return std::nullopt; field = field.substr(0, suffix); }
          const auto equal = field.find('=');
          if (equal == field.npos || equal == 0 || equal > 32 || field.size() - equal - 1 == 0 || field.size() - equal - 1 > 64 ||
              !values.emplace(std::string{field.substr(0, equal)}, std::string{field.substr(equal + 1)}).second || values.size() > 18)
            return std::nullopt;
        }
      }
      if (end == evidence.npos) break;
      offset = end + 1;
    }
    constexpr std::string_view fields[]{"msc", "version", "vendor", "vendor-major", "vendor-minor", "vendor-patch",
        "architecture", "pointer", "long", "bits", "order", "stl", "stl-update", "dynamic-crt", "debug-crt", "windows-minimum", "language", "language-level"};
    if (values.size() != std::size(fields)) return std::nullopt;
    for (const auto field : fields) if (!values.contains(std::string{field})) return std::nullopt;
    const auto number = [&](const char *name, int base = 10) -> std::optional<std::uint32_t> {
      std::string_view text{values.at(name)};
      // Upstream STL metadata uses C integer suffixes (for example
      // _MSVC_STL_UPDATE=202411L). Accept their grammar, not expressions.
      const auto last = text.find_last_not_of("uUlL");
      if (last == text.npos) return std::nullopt;
      std::string suffix{text.substr(last + 1)};
      if (suffix.find("lL") != suffix.npos || suffix.find("Ll") != suffix.npos) return std::nullopt;
      for (auto &byte : suffix) if (byte >= 'A' && byte <= 'Z') byte = static_cast<char>(byte - 'A' + 'a');
      if (!suffix.empty() && suffix != "u" && suffix != "l" && suffix != "ll" && suffix != "ul" && suffix != "lu" &&
          suffix != "ull" && suffix != "llu") return std::nullopt;
      text = text.substr(0, last + 1);
      if (base == 16 && (text.starts_with("0x") || text.starts_with("0X"))) text.remove_prefix(2);
      std::uint32_t value = 0; const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value, base);
      if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return std::nullopt;
      return value;
    };
    const auto msc = number("msc"), version = number("version"), pointer = number("pointer"), longBytes = number("long"), bits = number("bits"),
        stl = number("stl"), stlUpdate = number("stl-update"), dynamicCrt = number("dynamic-crt"), debugCrt = number("debug-crt"),
        major = number("vendor-major"), minor = number("vendor-minor"), patch = number("vendor-patch"), level = number("language-level");
    const auto minimum = number("windows-minimum", values.at("windows-minimum").starts_with("0x") || values.at("windows-minimum").starts_with("0X") ? 16 : 10);
    if (!msc || *msc < 1900 || *msc > 9999 || !version || *version / 100000 != *msc || !pointer || !longBytes || *longBytes != 4 ||
        !bits || *bits != 8 || !stl || !stlUpdate || !dynamicCrt || *dynamicCrt > 1 || !debugCrt || *debugCrt > 1 ||
        !major || !minor || !patch || !level || *level < (language == NativeLanguage::c ? 201710u : 202002u) ||
        !minimum || *minimum > 65535 || values.at("order") != "little" ||
        values.at("language") != (language == NativeLanguage::c ? "c" : "cxx")) return std::nullopt;
    const auto &arch = values.at("architecture"), &vendor = values.at("vendor");
    if ((arch != "x86_64" && arch != "aarch64" && arch != "i686") || *pointer != (arch == "i686" ? 4u : 8u) ||
        (vendor != "msvc" && vendor != "clang") || (vendor == "msvc" && (*major || *minor || *patch)) || (vendor == "clang" && !*major)) return std::nullopt;
    if (mode == NativeToolchainProbeMode::standard_library && language == NativeLanguage::cxx && *stl < 140) return std::nullopt;
    MsvcCompilerFacts facts;
    facts.vendor = vendor; facts.version = vendor == "clang" ? "clang-cl-" + std::to_string(*major) + '.' + std::to_string(*minor) + '.' + std::to_string(*patch) + "-msvc-" : "msvc-";
    facts.version += std::to_string(*version); facts.target = arch + "-pc-windows-msvc";
    facts.standardLibrary = mode == NativeToolchainProbeMode::standard_library && language == NativeLanguage::cxx ? "msvc-stl" : "unknown";
    facts.layout = {*pointer, *longBytes, *bits, "little", "unknown"};
    facts.material = "msvc-compiler-facts-v1\n";
    for (const auto &[name, value] : values) facts.material += name + '=' + value + '\n';
    return facts;
  }
}
