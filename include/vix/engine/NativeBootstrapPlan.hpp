#ifndef VIX_ENGINE_NATIVE_BOOTSTRAP_PLAN_HPP
#define VIX_ENGINE_NATIVE_BOOTSTRAP_PLAN_HPP

#include <vix/engine/BootstrapPlan.hpp>
#include <vix/engine/NativeBuild.hpp>

namespace vix::engine::bootstrap
{
  // Export only a complete successful cold native build. Commands originate
  // exclusively in Engine's normal manifest/planning pipeline; the source list
  // and order are never maintained independently by the bootstrap frontend.
  // Format 1 covers compile/archive/link graphs. Generated inputs, aliases,
  // inspections and runtime bundles require a prepared source closure first.
  [[nodiscard]] ReadResult export_native_plan(const NativeBuildResult &build);
}
#endif
