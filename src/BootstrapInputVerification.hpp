#ifndef VIX_ENGINE_BOOTSTRAP_INPUT_VERIFICATION_HPP
#define VIX_ENGINE_BOOTSTRAP_INPUT_VERIFICATION_HPP

#include <vix/engine/BootstrapPlan.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/InterruptionScope.hpp>
#include "NativeEnvironmentValue.hpp"
#include "NativeInputObservation.hpp"
#include "PhysicalPath.hpp"
#include <atomic>
#include <map>
#include <stdexcept>

namespace vix::engine::bootstrap::input_verification
{
  namespace fs = std::filesystem;
  inline constexpr std::uintmax_t maximumFileBytes = 256ULL * 1024 * 1024;
  inline constexpr std::uintmax_t maximumInputBytes = 2ULL * 1024 * 1024 * 1024;
  struct StopState
  {
    const InterruptionScope &signals;
    const std::atomic<bool> *requested;
    bool stopped() const noexcept { return signals.signal() || (requested && requested->load()); }
    void check() const { if (stopped()) throw std::runtime_error("bootstrap interrupted"); }
    static bool poll(void *state) noexcept { return static_cast<StopState *>(state)->stopped(); }
  };

  inline bool inside(const fs::path &path, const fs::path &root)
  {
    return detail::physical_relative_locator(path, root, 256).has_value();
  }

  struct InputObservations
  {
    std::map<fs::path, std::string> records;
    void check(const fs::path &path)
    {
      const auto current = detail::native_file_observation_identity(path);
      if (!current) throw std::runtime_error("bootstrap native input observation is unavailable");
      const auto [previous, inserted] = records.emplace(path, *current);
      if (!inserted && previous->second != *current)
        throw std::runtime_error("bootstrap input observation changed: " + path_to_utf8(path));
    }
  };

  inline void verify(const Plan &plan, const fs::path &source, const fs::path &operation, const StopState &stop,
      InputObservations &observations)
  {
    std::uintmax_t total = 0;
    for (const auto &input : plan.inputs)
    {
      stop.check();
      const auto path = path_from_utf8(expand(input.path, source, operation));
      if (input.path.starts_with("@source@/") && !inside(fs::canonical(path), source))
        throw std::runtime_error("bootstrap source input escapes its declared root");
      observations.check(path);
      const auto size = fs::file_size(path);
      if (size > maximumFileBytes || size > maximumInputBytes - total)
        throw std::runtime_error("bootstrap input exceeds its byte budget");
      total += size;
      const auto hash = sha256_file_bounded(path, maximumFileBytes);
      observations.check(path);
      stop.check();
      if (!hash || *hash != input.sha256) throw std::runtime_error("bootstrap input identity mismatch: " + input.path);
    }
    DirectoryBudget budget;
    for (const auto &directory : plan.directories)
    {
      stop.check();
      const auto path = path_from_utf8(expand(directory.path, source, operation));
      if (directory.path.starts_with("@source@") && !inside(fs::canonical(path), source))
        throw std::runtime_error("bootstrap namespace escapes its declared source root");
      observations.check(path);
      const auto hash = directory_identity(path, &budget);
      observations.check(path);
      if (!hash || *hash != directory.sha256) throw std::runtime_error("bootstrap include namespace changed: " + directory.path);
    }
    for (const auto &variable : plan.environment)
      if (native::detail::inherited_environment_identity(variable.path) != variable.sha256)
        throw std::runtime_error("bootstrap inherited tool environment changed: " + variable.path);
  }
}
#endif
