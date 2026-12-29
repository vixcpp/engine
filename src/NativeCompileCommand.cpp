#include "NativeCompileCommand.hpp"
#include "GnuNativeCompileCommand.hpp"
#include "MsvcNativeCompileCommand.hpp"

namespace vix::engine::native::detail
{
  NativeCompileCommand make_native_compile_command(const NativeCompileCommandInput &input, std::string_view family)
  {
    if (family == "gcc" || family == "clang" || family == "apple-clang") return make_gnu_native_compile_command(input);
    if (family == "msvc") return make_msvc_native_compile_command(input);
    NativeCompileCommand rejected; rejected.issue = "unsupported native compiler command dialect"; return rejected;
  }
}
