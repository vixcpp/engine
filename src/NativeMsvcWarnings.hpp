#ifndef VIX_ENGINE_NATIVE_MSVC_WARNINGS_HPP
#define VIX_ENGINE_NATIVE_MSVC_WARNINGS_HPP

#include <array>
#include <string_view>

namespace vix::engine::native::detail
{
  // Match the declared strict categories, not every optional backend notice.
  // /W4 includes shadowing, format and language-conformance diagnostics. Add
  // disabled-by-default conversion, virtual-hiding/destructor and parameter
  // diagnostics explicitly; /Wall remains an independent explicit selection.
  inline constexpr std::array<std::string_view, 8> msvc_strict_warning_options{
      "/W4", "/w14242", "/w14254", "/w14263", "/w14264", "/w14265", "/w14365", "/w44100"};

  inline bool msvc_virtual_warning(std::string_view option)
  { return option == "/w14263" || option == "/w14264" || option == "/w14265"; }
}

#endif
