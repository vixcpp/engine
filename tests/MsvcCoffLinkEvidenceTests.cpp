#include "../src/MsvcCoffLinkEvidence.hpp"
#include <iostream>
#include <stdexcept>

namespace d = vix::engine::native::detail;
namespace
{
  unsigned checks = 0;
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
}
int main()
{
  try
  {
    const auto empty = d::interpret_msvc_coff_link_evidence({});
    require(empty.valid() && empty.arguments.empty() && !empty.hasExports && !empty.suppressAllDefaultLibraries,
        "absence of directive evidence invented a runtime or export");
    const std::vector<std::string> sections{
        " /DEFAULTLIB:\"runtime name.lib\" /FAILIFMISMATCH:\"RuntimeLibrary=MD_DynamicRelease\" /EXPORT:value /INCLUDE:__required",
        "\xef\xbb\xbf-defaultlib:other.lib /NODEFAULTLIB:ignored.lib /ALTERNATENAME:weak=strong /EXPORT:@fastcall@8",
        " /DEFAULTLIB:\"runtime name.lib\" /NODEFAULTLIB /WX:NO /OPT:REF"};
    const auto parsed = d::interpret_msvc_coff_link_evidence(sections);
    require(parsed.valid() && parsed.defaultLibraries == std::vector<std::string>{"runtime name.lib", "other.lib", "runtime name.lib"} &&
        parsed.suppressedLibraries == std::vector<std::string>{"ignored.lib"} && parsed.hasExports && parsed.suppressAllDefaultLibraries,
        "default-library order, duplication, quote boundaries, suppression or export evidence was lost");
    require(parsed.arguments.size() == 12 && parsed.arguments[1] == "/FAILIFMISMATCH:RuntimeLibrary=MD_DynamicRelease" &&
        parsed.arguments[7] == "/EXPORT:@fastcall@8", "compatibility or decorated symbol evidence was rewritten or misclassified as a response file");
    const auto inference = d::interpret_msvc_coff_link_evidence({"/INFERASANLIBS"});
    require(inference.valid() && inference.addressRuntimeInference == true &&
        d::interpret_msvc_coff_link_evidence({"/INFERASANLIBS:NO"}).addressRuntimeInference == false &&
        !d::interpret_msvc_coff_link_evidence({"/INFERASANLIBS /INFERASANLIBS:NO"}).valid(),
        "object sanitizer inference was lost or conflicting evidence was silently accepted");
    const auto paths = d::interpret_msvc_coff_link_evidence({"/DEFAULTLIB:\"C:\\SDK files\\runtime.lib\" /DEFAULTLIB:\"..\\libraries\\part.lib\""});
    require(paths.valid() && paths.defaultLibraries == std::vector<std::string>{"C:\\SDK files\\runtime.lib", "..\\libraries\\part.lib"},
        "literal default-library path evidence was normalized, opened or lost");
    for (const auto *value : {"/DEFAULTLIB:", "/DEFAULTLIB:@opaque", "/NODEFAULTLIB:", "/EXPORT:", "/INCLUDE:",
        "/ALTERNATENAME:no-equal", "/ALTERNATENAME:=right", "/ALTERNATENAME:left=", "/FAILIFMISMATCH:key", "/FAILIFMISMATCH:=value",
        "/OUT:escaped.exe", "/PDB:escaped.pdb", "/IMPLIB:escaped.lib", "/LIBPATH:hidden", "/DEF:exports.def", "/MANIFESTINPUT:hidden.xml",
        "/WHOLEARCHIVE:hidden.lib", "@opaque.rsp", "hidden.obj", "/DEFAULTLIB:\"unterminated", "/unknown", "/WX\n"})
    {
      const auto rejected = d::interpret_msvc_coff_link_evidence({"/DEFAULTLIB:first.lib", value});
      require(!rejected.valid() && rejected.issue.find("section 2") != rejected.issue.npos,
          "malformed or unadmitted COFF directive did not report its evidence section");
    }
    require(!d::interpret_msvc_coff_link_evidence({std::string{"/DEFAULTLIB:bad\0.lib", 20}}).valid(), "embedded NUL hid a COFF directive operand");
    require(!d::interpret_msvc_coff_link_evidence({std::string{"/DEFAULTLIB:\xc0\xaf.lib"}}).valid(), "malformed UTF-8 became an authorized library name");
    require(!d::interpret_msvc_coff_link_evidence(std::vector<std::string>(4097)).valid(), "directive section budget was ignored");
    require(!d::interpret_msvc_coff_link_evidence({std::string(1024 * 1024 + 1, ' ')}).valid(), "aggregate evidence byte budget was ignored");
    std::string excessive;
    for (unsigned index = 0; index < 4096; ++index) excessive += "/WX ";
    require(d::interpret_msvc_coff_link_evidence({excessive, excessive}).valid() &&
        !d::interpret_msvc_coff_link_evidence({excessive, excessive, "/WX"}).valid(), "aggregate directive argument budget was ignored");
    for (unsigned repeat = 0; repeat < 100; ++repeat)
      require(d::interpret_msvc_coff_link_evidence(sections).arguments == parsed.arguments, "repeated COFF analysis retained mutable state");
    std::cout << checks << " bounded COFF linker interpretation checks passed; no process or filesystem access\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
