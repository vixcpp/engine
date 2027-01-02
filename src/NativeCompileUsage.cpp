#include <vix/engine/NativeCompileUsage.hpp>
#include <vix/engine/CompilationPolicy.hpp>
#include "NativeCompileRequirements.hpp"
#include "NativeMsvcWarnings.hpp"

namespace vix::engine::native
{
  NativeCompileUsageArguments native_compile_usage_arguments(const NativeCompileOptions &options,
      NativeLanguage language, std::string_view family)
  {
    NativeCompileUsageArguments result;
    const bool msvc = family == "msvc";
    if (!msvc && family != "gcc" && family != "clang" && family != "apple-clang")
    { result.issue = "unsupported native compiler usage dialect"; return result; }
    if (language != NativeLanguage::c && language != NativeLanguage::cxx)
    { result.issue = "invalid native compiler usage language"; return result; }
    if (options.warnings && *options.warnings != NativeWarningMode::default_ &&
        *options.warnings != NativeWarningMode::strict && *options.warnings != NativeWarningMode::omit)
    { result.issue = "invalid native warning policy"; return result; }
    if (!detail::valid_native_warning_options(options.gnuWarningOptions, false) ||
        !detail::valid_native_warning_options(options.msvcWarningOptions, true))
    { result.issue = "invalid or excessive native warning-options"; return result; }
    if (!msvc && options.msvcRuntime)
    { result.issue = "msvc-runtime requires the MSVC compiler dialect"; return result; }
    if (msvc && options.msvcRuntime && to_string(*options.msvcRuntime) == "unknown")
    { result.issue = "invalid msvc-runtime requirement"; return result; }
    if (msvc && options.pic.value_or(false))
    { result.issue = "explicit PIC is not an MSVC COFF compilation policy"; return result; }
    if (!msvc && options.pic.value_or(false)) result.earlyArguments.emplace_back("-fPIC");
    const bool cxx = language == NativeLanguage::cxx;
    auto &arguments = result.arguments;
    if (cxx)
    {
      if (options.exceptions) arguments.emplace_back(msvc ? *options.exceptions ? "/EHsc" : "/EHs-c-" :
          *options.exceptions ? "-fexceptions" : "-fno-exceptions");
      if (options.rtti) arguments.emplace_back(msvc ? *options.rtti ? "/GR" : "/GR-" :
          *options.rtti ? "-frtti" : "-fno-rtti");
    }
    if (options.warnings == NativeWarningMode::strict)
    {
      if (msvc)
      {
        const bool all = std::find(options.msvcWarningOptions.begin(), options.msvcWarningOptions.end(), "/Wall") !=
            options.msvcWarningOptions.end();
        for (const auto option : detail::msvc_strict_warning_options)
          if (!(all && option == "/W4") && (cxx || !detail::msvc_virtual_warning(option))) arguments.emplace_back(option);
      }
      else for (const auto option : gnu_strict_warning_options)
        if (cxx || option != "-Wnon-virtual-dtor") arguments.emplace_back(option);
    }
    if (options.warningsAsErrors) arguments.emplace_back(msvc ? *options.warningsAsErrors ? "/WX" : "/WX-" :
        *options.warningsAsErrors ? "-Werror" : "-Wno-error");
    const auto &warnings = msvc ? options.msvcWarningOptions : options.gnuWarningOptions;
    arguments.insert(arguments.end(), warnings.begin(), warnings.end());
    if (options.assertions) arguments.emplace_back(msvc ? *options.assertions ? "/UNDEBUG" : "/DNDEBUG" :
        *options.assertions ? "-UNDEBUG" : "-DNDEBUG");
    if (options.msvcRuntime)
    {
      switch (*options.msvcRuntime)
      {
      case NativeMsvcRuntime::dynamic: arguments.emplace_back("/MD"); break;
      case NativeMsvcRuntime::dynamic_debug: arguments.emplace_back("/MDd"); break;
      case NativeMsvcRuntime::static_: arguments.emplace_back("/MT"); break;
      case NativeMsvcRuntime::static_debug: arguments.emplace_back("/MTd"); break;
      }
    }
    return result;
  }
}
