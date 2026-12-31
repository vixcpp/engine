#include <vix/engine/BootstrapLauncher.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/InterruptionScope.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include "MsvcArgumentFile.hpp"
#include "BootstrapInputVerification.hpp"
#include "BootstrapWire.hpp"

#include <chrono>
#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>

namespace vix::engine::bootstrap
{
  namespace
  {
    namespace fs = std::filesystem;
    using input_verification::maximumFileBytes;
    using input_verification::inside;
    using input_verification::StopState;
    using input_verification::InputObservations;
    using input_verification::verify;
  }

  LaunchResult launch(const Plan &plan, const fs::path &sourceRoot, const fs::path &stateRoot, const LaunchOptions &options)
  {
    LaunchResult result;
    const auto fail = [&](std::string issue) { result.artifacts.clear(); result.issue = std::move(issue); return result; };
    if (const auto issue = validate(plan); !issue.empty()) return fail(issue);
    if (plan.format < 3 && std::any_of(plan.steps.begin(), plan.steps.end(), [](const Step &step) {
          return step.machineOutput && !step.archiveOutput && !step.linkImage;
        }))
      return fail("bootstrap compilation plan lacks actual dependency evidence; regenerate its recipe with the current Engine");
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
      // Membership uses native file identity only inside this operation,
      // after the corresponding bytes have been verified. This admits case,
      // symlink and hardlink aliases without turning metadata into a persistent
      // content identity or repeatedly hashing every input for each object.
      std::set<std::string> verifiedFiles;
      for (const auto &input : plan.inputs)
      {
        stop.check();
        const auto path = path_from_utf8(expand(input.path, source, result.operation));
        observations.check(path);
        const auto physical = fs::canonical(path);
        observations.check(physical); observations.check(path);
        verifiedFiles.insert(observations.records.at(physical));
      }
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
        if (step.compileEvidence)
        {
          const auto &evidence = *step.compileEvidence;
          const auto report = result.operation / path_from_utf8(evidence.report);
          std::string issue;
          const auto text = wire::read_document(report, "bootstrap compiler dependency report", issue);
          if (!text || sha256_hex(*text) != produced.at(evidence.report))
            return fail(issue.empty() ? "bootstrap compiler dependency report changed during validation" : issue);
          const auto object = result.operation / path_from_utf8(step.outputs.front());
          const auto parsed = parse_compiler_dependency_file_text(*text, evidence.format, object, issue, report);
          std::vector<fs::path> dependencies;
          const auto input = path_from_utf8(expand(evidence.source, source, result.operation));
          if (!parsed || !parsed_compiler_dependency_file_matches(*parsed, evidence.format, input, object, dependencies, issue))
            return fail("bootstrap compiler dependency report does not match its compilation: " + issue);
          if (dependencies.size() > maximum_entries) return fail("bootstrap compilation exceeds its dependency count limit");
          for (const auto &dependency : dependencies)
          {
            stop.check();
            if (dependency.native().size() > maximum_text_bytes)
              return fail("bootstrap compilation dependency exceeds its path limit");
            const auto physical = fs::canonical(dependency);
            observations.check(physical);
            if (!verifiedFiles.contains(observations.records.at(physical)))
              return fail("bootstrap compiler dependency is not a verified input or has changed: " + path_to_utf8(dependency));
          }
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
