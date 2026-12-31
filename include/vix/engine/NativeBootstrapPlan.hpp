#ifndef VIX_ENGINE_NATIVE_BOOTSTRAP_PLAN_HPP
#define VIX_ENGINE_NATIVE_BOOTSTRAP_PLAN_HPP

#include <vix/engine/BootstrapPlan.hpp>
#include <vix/engine/NativeBuild.hpp>

namespace vix::engine::bootstrap
{
  // Export only a complete successful cold native build. Commands originate
  // exclusively in Engine's normal manifest/planning pipeline; the source list
  // and order are never maintained independently by the bootstrap frontend.
  // New exports use format 3 with actual compiler dependency evidence.
  // This covers compile/archive/link graphs. Generated inputs, aliases,
  // inspections and runtime bundles require a prepared source closure first.
  // Observed tool files retain byte identities, while their lookup directories
  // retain structural witnesses, including missing candidates and symlinks.
  // Inherited native snapshots are rejected until they can be exported in full.
  [[nodiscard]] ReadResult export_native_plan(const NativeBuildResult &build);
}
#endif
