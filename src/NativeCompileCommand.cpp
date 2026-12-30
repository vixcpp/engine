#include "NativeCompileCommand.hpp"
#include "NativeCompilerArguments.hpp"
#include "GnuNativeCompileCommand.hpp"
#include "MsvcNativeCompileCommand.hpp"

namespace vix::engine::native::detail
{
  NativeCompilerArguments resolve_native_compiler_arguments(const std::vector<std::string> &arguments,
      const std::filesystem::path &owner, std::string_view compilerFamily)
  {
    if (compilerFamily == "gcc" || compilerFamily == "clang" || compilerFamily == "apple-clang")
      return resolve_gnu_native_compiler_arguments(arguments, owner);
    if (compilerFamily == "msvc") return resolve_msvc_native_compiler_arguments(arguments, owner);
    NativeCompilerArguments rejected; rejected.issue = "unsupported native compiler argument dialect"; return rejected;
  }

  NativeCompileCommand make_native_compile_command(const NativeCompileCommandInput &input, std::string_view family)
  {
    if (family == "gcc" || family == "clang" || family == "apple-clang") return make_gnu_native_compile_command(input);
    if (family == "msvc") return make_msvc_native_compile_command(input);
    NativeCompileCommand rejected; rejected.issue = "unsupported native compiler command dialect"; return rejected;
  }
}
