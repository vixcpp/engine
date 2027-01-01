#ifndef VIX_ENGINE_NATIVE_COMPILE_DATABASE_HPP
#define VIX_ENGINE_NATIVE_COMPILE_DATABASE_HPP

#include <vix/engine/NativeBuildPlanner.hpp>
#include <optional>
#include <string>

namespace vix::engine::native
{
  struct NativeCompileDatabase
  {
    std::optional<std::string> json;
    std::string issue;
  };

  // Pure bounded tooling projection. Request retainCompileCommands before
  // planning to include cached units. Logical argv originates in the native
  // backend before output staging; this is not another execution/publication
  // pipeline or a hermetic description of the inherited tool environment.
  [[nodiscard]] NativeCompileDatabase native_compilation_database(const NativeBuildPlan &plan);
}
#endif
