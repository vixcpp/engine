#ifndef VIX_ENGINE_GNU_NATIVE_COMPILE_COMMAND_HPP
#define VIX_ENGINE_GNU_NATIVE_COMPILE_COMMAND_HPP

#include "NativeCompileCommand.hpp"

namespace vix::engine::native::detail
{
  using GnuNativeCompileInput = NativeCompileCommandInput;
  using GnuNativeCompileCommand = NativeCompileCommand;

  [[nodiscard]] GnuNativeCompileCommand make_gnu_native_compile_command(const GnuNativeCompileInput &input);
}
#endif
