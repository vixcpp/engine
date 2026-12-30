#include <vix/engine/BootstrapLauncher.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/InterruptionScope.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include "MsvcArgumentFile.hpp"
#include "NativeEnvironmentValue.hpp"
#include "NativeInputObservation.hpp"
#include "PhysicalPath.hpp"

#include <chrono>
#include <algorithm>
#include <fstream>
#include <map>
#include <stdexcept>

namespace vix::engine::bootstrap
{
  namespace
  {
    namespace fs = std::filesystem;
    constexpr std::uintmax_t maximumFileBytes = 256ULL * 1024 * 1024;
    constexpr std::uintmax_t maximumInputBytes = 2ULL * 1024 * 1024 * 1024;
    struct StopState
    {
      const InterruptionScope &signals;
      const std::atomic<bool> *requested;
      bool stopped() const noexcept { return signals.signal() || (requested && requested->load()); }
      void check() const { if (stopped()) throw std::runtime_error("bootstrap interrupted"); }
      static bool poll(void *state) noexcept { return static_cast<StopState *>(state)->stopped(); }
    };

    bool inside(const fs::path &path, const fs::path &root)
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

    void verify(const Plan &plan, const fs::path &source, const fs::path &operation, const StopState &stop,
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

  LaunchResult launch(const Plan &plan, const fs::path &sourceRoot, const fs::path &stateRoot, const LaunchOptions &options)
  {
    LaunchResult result;
    const auto fail = [&](std::string issue) { result.artifacts.clear(); result.issue = std::move(issue); return result; };
    if (const auto issue = validate(plan); !issue.empty()) return fail(issue);
    InterruptionScope signals(options.forwardInterrupts);
    if (!signals.valid()) return fail("cannot own bootstrap interruption policy");
    StopState stop{signals, options.stopRequested};
    try
    {
      stop.check();
      const auto source = fs::canonical(sourceRoot);
      if (!fs::is_directory(source)) return fail("bootstrap source root is not a directory");
      if (inside(fs::weakly_canonical(fs::absolute(stateRoot)), source))
        return fail("bootstrap state must be outside the immutable source root");
      fs::create_directories(stateRoot);
      const auto state = fs::canonical(stateRoot);
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto path = state / ("bootstrap-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(path)) { result.operation = path; break; }
      }
      if (result.operation.empty()) return fail("cannot create private bootstrap operation");
      fs::permissions(result.operation, fs::perms::owner_all, fs::perm_options::replace);
      InputObservations observations;
      verify(plan, source, result.operation, stop, observations);
      std::map<std::string, std::string> produced;
      for (const auto &step : plan.steps)
      {
        stop.check();
        process::Command command;
        for (const auto &argument : step.arguments) command.argv.push_back(expand(argument, source, result.operation));
        command.workingDirectory = path_from_utf8(expand(step.directory, source, result.operation));
        if (!inside(fs::canonical(command.workingDirectory), source)) return fail("bootstrap working directory escapes source root");
        for (const auto &[name, value] : step.environment)
          command.environment.emplace_back(name, expand(value, source, result.operation));
        command.inheritEnvironment = step.inheritEnvironment;
        for (const auto &output : step.outputs) fs::create_directories((result.operation / path_from_utf8(output)).parent_path());
        detail::MsvcArgumentFile arguments(command, step.msvcArgumentFile);
        if (!arguments.issue().empty()) return fail(arguments.issue());
        process::ObservationOptions observation;
        observation.ownProcessGroup = true;
        observation.retireDescendantsOnExit = true;
        observation.stopRequested = options.stopRequested;
        observation.stopContext = &stop; observation.pollStop = &StopState::poll;
        observation.retainedBytes = 1024 * 1024;
        const auto ran = process::observe(command, observation);
        if (stop.stopped() || ran.interrupted)
        { result.cancelled = true; return fail("bootstrap interrupted"); }
        if (!arguments.validate()) return fail("bootstrap MSVC argument transport changed");
        if (!ran.started || ran.exitCode != 0 || ran.terminatingSignal || !ran.captureComplete || !ran.evidenceComplete)
          return fail("bootstrap step failed: " + step.id + ": " + ran.errorMessage + "\n" + ran.stdoutEvidence + ran.stderrEvidence);
        for (const auto &output : step.outputs)
        {
          const auto path = result.operation / path_from_utf8(output);
          const auto hash = sha256_file_bounded(path, maximumFileBytes);
          if (fs::symlink_status(path).type() != fs::file_type::regular || !inside(fs::canonical(path), result.operation) || !hash)
            return fail("bootstrap step did not produce its complete declared outputs: " + step.id);
          produced.emplace(output, *hash);
        }
        if (step.machineOutput)
        {
          const auto path = result.operation / path_from_utf8(step.outputs.front());
          const auto info = native::inspect_native_artifact(path);
          const auto platform = native::native_host_source_platform();
          auto issue = native::native_artifact_target_issue(info, platform, step.archiveOutput);
          if (step.linkImage && (info.archive || info.machines.empty() ||
              std::any_of(info.machines.begin(), info.machines.end(), [](const auto &machine) {
                return machine.format == native::NativeObjectFormat::coff || machine.format == native::NativeObjectFormat::llvm_bitcode;
              }))) issue = "linker did not produce a final machine image";
          if (step.linkImage && platform.operatingSystem == native::NativeOperatingSystem::windows &&
              (info.peImages.size() != 1 || info.peImages.front().dynamicLibrary != step.sharedImage))
            issue = "PE image kind contradicts the executable or DLL target";
          if (step.linkImage && platform.operatingSystem == native::NativeOperatingSystem::macos &&
              std::any_of(info.machines.begin(), info.machines.end(), [&](const auto &machine) {
                return machine.appleFileType && *machine.appleFileType != (step.sharedImage ? 6u : 2u);
              })) issue = "Mach-O image kind contradicts the executable or dylib target";
          if (!issue.empty()) return fail("bootstrap machine output is incompatible: " + step.id + ": " + issue);
          if (sha256_file_bounded(path, maximumFileBytes) != std::optional{produced.at(step.outputs.front())})
            return fail("bootstrap machine output changed during format inspection");
        }
      }
      verify(plan, source, result.operation, stop, observations);
      stop.check();
      std::string issue;
      const auto encoded = encode(plan, issue);
      if (!encoded) return fail(issue);
      std::string receipt = "VIX-BOOTSTRAP-COMPLETE\n1\n" + sha256_hex(*encoded) + "\n";
      for (const auto &[file, expected] : produced)
      {
        stop.check();
        if (sha256_file_bounded(result.operation / path_from_utf8(file), maximumFileBytes) != std::optional{expected})
          return fail("bootstrap output changed before completion publication");
        receipt += expected + " " + file + "\n";
      }
      for (const auto &artifact : plan.artifacts)
      {
        const auto path = result.operation / path_from_utf8(artifact);
        const auto hash = sha256_file_bounded(path, maximumFileBytes);
        if (!hash || produced.at(artifact) != *hash) return fail("completed bootstrap artifact changed before publication");
        result.artifacts.push_back(path);
      }
      const auto temporary = result.operation / ".bootstrap-complete.tmp";
      std::ofstream stream(temporary, std::ios::binary);
      stream << receipt; stream.close();
      if (!stream) return fail("cannot write complete bootstrap receipt");
      stop.check();
      fs::rename(temporary, result.operation / ".bootstrap-complete");
      result.succeeded = true;
      return result;
    }
    catch (const std::exception &error)
    {
      if (stop.stopped()) { result.cancelled = true; return fail("bootstrap interrupted"); }
      return fail(error.what());
    }
  }
}
