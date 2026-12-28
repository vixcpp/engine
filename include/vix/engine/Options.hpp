/**
 * @file Options.hpp
 *
 * Stable options accepted by Vix Engine.
 */
#ifndef VIX_ENGINE_OPTIONS_HPP
#define VIX_ENGINE_OPTIONS_HPP

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <vix/engine/BuildTask.hpp>
#include <vix/engine/BuildScheduler.hpp>
#include <vix/engine/BuildTools.hpp>
#include <vix/engine/Event.hpp>

namespace vix::engine
{
  namespace fs = std::filesystem;

  /**
   * @brief Minimal execution options shared by build-like workflows.
   *
   * This structure intentionally excludes CLI-only concerns such as colors,
   * progress rendering, Cloud reporting, and command-line parsing.
   */
  struct Options
  {
    fs::path projectDir;
    fs::path buildDir;
    std::string preset{"dev-ninja"};
    std::string targetTriple;
    std::string sysroot;
    std::string buildTarget;
    std::vector<std::string> cmakeArgs;
    int jobs{0};
    bool stopOnFirstFailure{true};
    bool clean{false};
    bool verbose{false};
    bool explain{false};
    bool useCache{true};
    bool linkStatic{false};
    LinkerMode linker{LinkerMode::Auto};
    LauncherMode launcher{LauncherMode::Auto};

    // A resolved task plan. CLI policy and project discovery happen before this
    // boundary; every command is passed as an argv vector, never shell text.
    std::vector<BuildTask> tasks;
    // Engine-owned graph/cache planners may execute a task through a qualified
    // cache path. Engine still validates and schedules the dependency graph.
    // The callback must return a terminal task result and cooperate with stop.
    // Positive task time limits require the built-in process provider instead.
    BuildTaskExecutor taskExecutor;
    const std::atomic<bool> *stopRequested{nullptr};
    bool forwardInterrupts{false};
    // Optional live data-only event sink. Callbacks may run concurrently on
    // worker threads and are never invoked under the event journal lock.
    // They must return promptly and synchronize their own state. Exceptions
    // are ignored; presentation remains a caller responsibility.
    std::function<void(const Event &)> onEvent;
  };

} // namespace vix::engine

#endif
