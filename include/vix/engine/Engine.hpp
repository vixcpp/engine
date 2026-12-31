/**
 * @file Engine.hpp
 *
 * Public Vix Engine entry point.
 */
#ifndef VIX_ENGINE_ENGINE_HPP
#define VIX_ENGINE_ENGINE_HPP

#include <vix/engine/ExecutionResult.hpp>
#include <vix/engine/Options.hpp>
#include <vix/engine/NativeBuild.hpp>
#include <vix/engine/NativePreparedLibrary.hpp>
#include <vix/engine/InterruptionScopeFwd.hpp>

namespace vix::engine
{
  /**
   * @brief Native project construction and resolved task execution.
   *
   * Frontends provide verified local dependencies and presentation policy.
   * The Engine owns planning, execution, cache evidence and publication.
   */
  class Engine
  {
  public:
    ExecutionResult execute(const Options &options) const;
    [[nodiscard]] NativeBuildResult build(const NativeBuildRequest &request) const;
    // Build a selected local library with the ordinary Engine, retaining its
    // complete publication/input observations for another resolved graph.
    [[nodiscard]] NativeLibraryBuildResult build_native_library(const NativeBuildRequest &request) const;
    // Strengthen the observations when a dependent final build requires
    // standard-library facts that an archive alone would not need. This never
    // weakens a backend's mandatory compiler/SDK/runtime checks.
    [[nodiscard]] NativeLibraryBuildResult build_native_library(const NativeBuildRequest &request,
        bool requireStandardLibraryObservation) const;
    [[nodiscard]] NativeBuildResult check_native_compile_test(
        const NativeBuildRequest &request, const std::string &registration) const;
    // Owns the project lock and interruption scope. The borrowed-scope overload
    // is for frontends already holding NativeBuildLock through final publication.
    [[nodiscard]] NativePreparationResult prepare_native_inputs(
        const NativePreparationRequest &request, const Options &options) const;
    [[nodiscard]] NativePreparationResult prepare_native_inputs(
        const NativePreparationRequest &request, const Options &options,
        const InterruptionScope &signals) const;
    // Low-level orchestration for frontends already holding NativeBuildLock.
    // Executes the declared native tasks and post-publication inspections,
    // validating their configuration and publication evidence.
    [[nodiscard]] NativePlanExecution execute_native_plan(
        const native::NativeBuildPlan &plan, const Options &options) const;
    // Borrow an operation-wide scope through publication. Its signal policy
    // supersedes forwardInterrupts, which controls only internally owned scopes.
    [[nodiscard]] NativePlanExecution execute_native_plan(
        const native::NativeBuildPlan &plan, const Options &options,
        const InterruptionScope &signals) const;
  private:
    NativeBuildResult build_impl(const NativeBuildRequest &, const std::optional<std::string> &compileTest,
        bool localLibraryOnly = false, bool requireStandardLibraryObservation = false) const;
    ExecutionResult execute_impl(const Options &, const process::detail::SignalScope *) const;
    NativePlanExecution execute_native_plan_impl(const native::NativeBuildPlan &,
        const Options &, const process::detail::SignalScope *) const;
  };

} // namespace vix::engine

#endif
